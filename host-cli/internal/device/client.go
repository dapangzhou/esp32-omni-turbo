package device

import (
	"bufio"
	"crypto/sha256"
	_ "embed"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"

	"phone-turbo/internal/adb"
)

//go:embed phone-turbo-server.dex
var embeddedDex []byte

const (
	DefaultPort     = 19800
	RemoteDexPath   = "/data/local/tmp/phone-turbo-server.dex"
	RemoteHashPath  = "/data/local/tmp/phone-turbo-server.sha256"
	RemoteLogPath   = "/data/local/tmp/phone-turbo.log"
	AbstractSock    = "phone_turbo"
	ExpectedVersion = "2.1.0-L5"
)

// Node 表示屏幕上的一个 UI 控件节点。
type Node struct {
	Text      string `json:"text"`
	Desc      string `json:"desc"`
	Label     string `json:"label"`
	Clickable bool   `json:"clickable"`
	X         int    `json:"x"`
	Y         int    `json:"y"`
	Bounds    [4]int `json:"bounds"`
	Res       string `json:"res"`
}

// NodesResp 是 UI / FIND 接口返回的结构。
type NodesResp struct {
	OK        bool   `json:"ok"`
	Error     string `json:"error,omitempty"`
	ElapsedMs int64  `json:"elapsed_ms"`
	Count     int    `json:"count"`
	Nodes     []Node `json:"nodes"`
}

// InfoResp 是手机端常驻内核的实时设备状态。
type InfoResp struct {
	OK        bool   `json:"ok"`
	Error     string `json:"error,omitempty"`
	Version   string `json:"version"`
	Width     int    `json:"width"`
	Height    int    `json:"height"`
	Awake     bool   `json:"awake"`
	Package   string `json:"package"`
	UptimeMs  int64  `json:"uptime_ms"`
	ElapsedMs int64  `json:"elapsed_ms"`
}

// Client 维护与手机端常驻 PhoneTurboServer 的复用长连接。
type Client struct {
	mu     sync.Mutex
	adbCli *adb.Client
	serial string
	port   int
	conn   net.Conn
	reader *bufio.Reader
}

// NewClient 创建手机端常驻内核客户端。
func NewClient(adbCli *adb.Client, serial string, port int) *Client {
	if port <= 0 {
		port = DefaultPort
	}
	return &Client{
		adbCli: adbCli,
		serial: serial,
		port:   port,
	}
}

// Close 关闭复用长连接。
func (c *Client) Close() {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.conn != nil {
		_ = c.conn.Close()
		c.conn = nil
		c.reader = nil
	}
}

// EmbeddedHash 返回内嵌 DEX 的短 SHA256。
func EmbeddedHash() string {
	sum := sha256.Sum256(embeddedDex)
	return hex.EncodeToString(sum[:])[:16]
}

// TryQuickPing 极速探活（跳过 adb devices，直接探测本机转发端口是否已有热内核，耗时 ~5–15ms）。
func (c *Client) TryQuickPing() (*InfoResp, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if err := c.dialLocalLocked(350 * time.Millisecond); err != nil {
		return nil, false
	}
	magic, payload, err := c.roundTripLocked("PING", 500*time.Millisecond)
	if err != nil || magic != "JSON" {
		c.resetConnLocked()
		return nil, false
	}
	var resp InfoResp
	if json.Unmarshal(payload, &resp) != nil || !resp.OK || resp.Version != ExpectedVersion {
		c.resetConnLocked()
		return nil, false
	}
	return &resp, true
}

// TryQuickInfo 单次 INFO 读取热内核完整状态（~10ms）；内核未就绪时直接返回 false，不触发冷启动部署。
func (c *Client) TryQuickInfo() (*InfoResp, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if err := c.dialLocalLocked(350 * time.Millisecond); err != nil {
		return nil, false
	}
	magic, payload, err := c.roundTripLocked("INFO", 600*time.Millisecond)
	if err != nil || magic != "JSON" {
		c.resetConnLocked()
		return nil, false
	}
	var resp InfoResp
	if json.Unmarshal(payload, &resp) != nil || !resp.OK || resp.Version != ExpectedVersion {
		c.resetConnLocked()
		return nil, false
	}
	return &resp, true
}

// EnsureReady 确保手机端已部署最新 PhoneTurboServer 并建立本地端口转发。
// 热路径：若未显式指定其他 serial 且本地转发端口 PING 通过，零 adb 调用瞬间放行！
func (c *Client) EnsureReady(forceRestart bool) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	if !forceRestart && c.conn != nil {
		return nil
	}
	if !forceRestart && c.serial == "" {
		if err := c.dialLocalLocked(300 * time.Millisecond); err == nil {
			magic, payload, err := c.roundTripLocked("PING", 450*time.Millisecond)
			if err == nil && magic == "JSON" {
				var p InfoResp
				if json.Unmarshal(payload, &p) == nil && p.OK && p.Version == ExpectedVersion {
					return nil
				}
			}
			c.resetConnLocked()
		}
	}

	// 冷路径 / 指定 serial / 需要重启：通过 ADB 自动部署并拉起
	if c.serial == "" {
		s, err := c.adbCli.PickSerial("")
		if err != nil {
			return err
		}
		c.serial = s
	}

	// 先建端口转发再试探是否已在跑最新版本
	if err := c.adbCli.Forward(c.serial, c.port, AbstractSock); err != nil {
		return fmt.Errorf("adb forward 失败: %w", err)
	}
	if !forceRestart {
		if err := c.dialLocalLocked(300 * time.Millisecond); err == nil {
			magic, payload, err := c.roundTripLocked("PING", 450*time.Millisecond)
			if err == nil && magic == "JSON" {
				var p InfoResp
				if json.Unmarshal(payload, &p) == nil && p.OK && p.Version == ExpectedVersion {
					return nil
				}
			}
			c.resetConnLocked()
		}
	}

	// 检查手机端 DEX 哈希是否一致，不一致则自动同步推送内嵌 DEX
	wantHash := EmbeddedHash()
	curHash, _ := c.adbCli.Shell(c.serial, "cat "+RemoteHashPath+" 2>/dev/null || true", 3*time.Second)
	if strings.TrimSpace(curHash) != wantHash {
		tmpDex := filepath.Join(c.adbCli.CacheDir, "phone-turbo-server-"+wantHash+".dex")
		if err := os.WriteFile(tmpDex, embeddedDex, 0o644); err != nil {
			return err
		}
		if err := c.adbCli.PushFile(c.serial, tmpDex, RemoteDexPath); err != nil {
			return err
		}
		_, _ = c.adbCli.Shell(c.serial, fmt.Sprintf("printf '%s' > %s", wantHash, RemoteHashPath), 3*time.Second)
	}

	// 清理旧实例并后台拉起常驻进程（使用 setsid + 短暂留白避免 Android adbd PTY 瞬退发 SIGHUP 误杀）
	_, _ = c.adbCli.Shell(c.serial, "pkill -f '[P]honeTurboServer' 2>/dev/null || true", 3*time.Second)
	time.Sleep(150 * time.Millisecond)
	startCmd := fmt.Sprintf("setsid sh -c 'CLASSPATH=%s app_process / PhoneTurboServer %s </dev/null >%s 2>&1' </dev/null >/dev/null 2>&1 & sleep 0.25",
		RemoteDexPath, AbstractSock, RemoteLogPath)
	if _, err := c.adbCli.Shell(c.serial, startCmd, 4*time.Second); err != nil {
		return fmt.Errorf("拉起 PhoneTurboServer 失败: %w", err)
	}

	// 轮询等待就绪（通常 150–350ms 完成启动）
	deadline := time.Now().Add(4 * time.Second)
	for time.Now().Before(deadline) {
		time.Sleep(80 * time.Millisecond)
		if err := c.dialLocalLocked(250 * time.Millisecond); err != nil {
			continue
		}
		magic, payload, err := c.roundTripLocked("PING", 400*time.Millisecond)
		if err == nil && magic == "JSON" {
			var p InfoResp
			if json.Unmarshal(payload, &p) == nil && p.OK {
				return nil
			}
		}
		c.resetConnLocked()
	}
	logOut, _ := c.adbCli.Shell(c.serial, "tail -n 20 "+RemoteLogPath+" 2>/dev/null || true", 3*time.Second)
	return fmt.Errorf("PhoneTurboServer 启动超时，日志: %s", strings.TrimSpace(logOut))
}

// Stop 停止手机端常驻内核。
func (c *Client) Stop() error {
	c.Close()
	serial := c.serial
	if serial == "" {
		s, err := c.adbCli.PickSerial("")
		if err != nil {
			return err
		}
		serial = s
	}
	_, err := c.adbCli.Shell(serial, "pkill -f '[P]honeTurboServer' 2>/dev/null || true", 3*time.Second)
	return err
}

func (c *Client) dialLocalLocked(timeout time.Duration) error {
	if c.conn != nil {
		return nil
	}
	conn, err := net.DialTimeout("tcp", fmt.Sprintf("127.0.0.1:%d", c.port), timeout)
	if err != nil {
		return err
	}
	if tc, ok := conn.(*net.TCPConn); ok {
		_ = tc.SetNoDelay(true)
		_ = tc.SetKeepAlive(true)
	}
	c.conn = conn
	c.reader = bufio.NewReaderSize(conn, 65536)
	return nil
}

func (c *Client) resetConnLocked() {
	if c.conn != nil {
		_ = c.conn.Close()
		c.conn = nil
		c.reader = nil
	}
}

func (c *Client) roundTripLocked(line string, timeout time.Duration) (string, []byte, error) {
	if c.conn == nil {
		return "", nil, errors.New("not connected")
	}
	_ = c.conn.SetDeadline(time.Now().Add(timeout))
	if _, err := io.WriteString(c.conn, line+"\n"); err != nil {
		return "", nil, err
	}
	var hdr [8]byte
	if _, err := io.ReadFull(c.reader, hdr[:]); err != nil {
		return "", nil, err
	}
	magic := string(hdr[:4])
	length := binary.BigEndian.Uint32(hdr[4:8])
	if length > 32*1024*1024 {
		return "", nil, fmt.Errorf("response frame too large: %d", length)
	}
	payload := make([]byte, length)
	if _, err := io.ReadFull(c.reader, payload); err != nil {
		return "", nil, err
	}
	return magic, payload, nil
}

// Call 发送命令：热路径零 PING 直连发送（砍掉多余 Wi-Fi RTT），失败自动部署/拉起内核后重试一次。
func (c *Client) Call(line string, timeout time.Duration) (string, []byte, error) {
	c.mu.Lock()
	// 热路径：未显式切换其他 serial 时，直接拨本机转发端口发业务指令，零 PING 往返
	if c.conn == nil && c.serial == "" {
		_ = c.dialLocalLocked(180 * time.Millisecond)
	}
	if c.conn != nil {
		magic, payload, err := c.roundTripLocked(line, timeout)
		if err == nil {
			c.mu.Unlock()
			return magic, payload, nil
		}
		c.resetConnLocked()
	}
	c.mu.Unlock()

	// 冷路径 / 断线自愈：自动校验 DEX、拉起常驻内核并建立 adb forward
	if err := c.EnsureReady(false); err != nil {
		return "", nil, err
	}
	c.mu.Lock()
	magic, payload, err := c.roundTripLocked(line, timeout)
	if err != nil {
		c.resetConnLocked()
	}
	c.mu.Unlock()
	return magic, payload, err
}

// CallJSON 发送命令并解析 JSON map 响应。
func (c *Client) CallJSON(line string, timeout time.Duration) (map[string]any, error) {
	magic, payload, err := c.Call(line, timeout)
	if err != nil {
		return nil, err
	}
	if magic != "JSON" {
		return nil, fmt.Errorf("unexpected frame type %q", magic)
	}
	var m map[string]any
	if err := json.Unmarshal(payload, &m); err != nil {
		return nil, err
	}
	if ok, _ := m["ok"].(bool); !ok {
		errMsg, _ := m["error"].(string)
		return m, errors.New(errMsg)
	}
	return m, nil
}

// ======================== 高阶便捷方法 ========================

func (c *Client) Info() (*InfoResp, error) {
	magic, payload, err := c.Call("INFO", 4*time.Second)
	if err != nil {
		return nil, err
	}
	if magic != "JSON" {
		return nil, fmt.Errorf("unexpected frame %q", magic)
	}
	var resp InfoResp
	if err := json.Unmarshal(payload, &resp); err != nil {
		return nil, err
	}
	if !resp.OK {
		return nil, errors.New(resp.Error)
	}
	return &resp, nil
}

func (c *Client) Tap(x, y int) (map[string]any, error) {
	return c.CallJSON(fmt.Sprintf("TAP\t%d\t%d", x, y), 4*time.Second)
}

// TapHold 在 (x, y) 按住指定毫秒实现长按（DOWN/UP 之间插入 holdMs 延时）。
func (c *Client) TapHold(x, y, holdMs int) (map[string]any, error) {
	if holdMs < 8 {
		holdMs = 8
	}
	timeout := time.Duration(holdMs)*time.Millisecond + 4*time.Second
	return c.CallJSON(fmt.Sprintf("TAP\t%d\t%d\t%d", x, y, holdMs), timeout)
}

// TapMulti 在同一位置连击 count 次（count=2 即双击），每次按下 holdMs，连击间隔由内核固定 80ms。
func (c *Client) TapMulti(x, y, holdMs, count int) (map[string]any, error) {
	if holdMs < 8 {
		holdMs = 8
	}
	if count < 1 {
		count = 1
	}
	if count > 5 {
		count = 5
	}
	timeout := time.Duration(holdMs*count+80*(count-1))*time.Millisecond + 4*time.Second
	return c.CallJSON(fmt.Sprintf("TAP\t%d\t%d\t%d\t%d", x, y, holdMs, count), timeout)
}

func uiLabelsSignature(resp *NodesResp) string {
	if resp == nil {
		return ""
	}
	labs := make([]string, 0, len(resp.Nodes))
	for _, n := range resp.Nodes {
		l := strings.TrimSpace(n.Label)
		if l == "" {
			continue
		}
		pureNum := true
		for _, r := range l {
			if r < '0' || r > '9' {
				pureNum = false
				break
			}
		}
		if pureNum {
			continue
		}
		labs = append(labs, l)
	}
	sort.Strings(labs)
	return strings.Join(labs, "\x1f")
}

// WaitStable 轮询可见控件树直到界面签名连续 quietMs 保持不变（最多等待 timeoutMs）。
func (c *Client) WaitStable(timeoutMs, quietMs int) (int64, bool, error) {
	if timeoutMs <= 0 {
		timeoutMs = 3000
	}
	if quietMs <= 0 {
		quietMs = 350
	}
	t0 := time.Now()
	deadline := t0.Add(time.Duration(timeoutMs) * time.Millisecond)
	var lastSig string
	var stableSince time.Time
	initialized := false
	for {
		resp, err := c.UI(false, false)
		if err != nil {
			return time.Since(t0).Milliseconds(), false, err
		}
		sig := uiLabelsSignature(resp)
		now := time.Now()
		if initialized && sig == lastSig {
			if stableSince.IsZero() {
				stableSince = now
			}
			if now.Sub(stableSince) >= time.Duration(quietMs)*time.Millisecond {
				return time.Since(t0).Milliseconds(), true, nil
			}
		} else {
			initialized = true
			lastSig = sig
			stableSince = now
		}
		if !now.Before(deadline) {
			return time.Since(t0).Milliseconds(), false, nil
		}
		time.Sleep(120 * time.Millisecond)
	}
}

func (c *Client) Swipe(x1, y1, x2, y2, durMs int, natural bool) (map[string]any, error) {
	nat := 1
	if !natural {
		nat = 0
	}
	timeout := time.Duration(durMs)*time.Millisecond + 4*time.Second
	return c.CallJSON(fmt.Sprintf("SWIPE\t%d\t%d\t%d\t%d\t%d\t%d", x1, y1, x2, y2, durMs, nat), timeout)
}

func (c *Client) Key(name string) (map[string]any, error) {
	return c.CallJSON("KEY\t"+sanitizeArg(name), 4*time.Second)
}

func (c *Client) Text(content string) (map[string]any, error) {
	return c.CallJSON("TEXT\t"+sanitizeArg(content), 6*time.Second)
}

func (c *Client) UI(includeEmpty, allWindows bool) (*NodesResp, error) {
	ie, aw := 0, 0
	if includeEmpty {
		ie = 1
	}
	if allWindows {
		aw = 1
	}
	magic, payload, err := c.Call(fmt.Sprintf("UI\t%d\t%d", ie, aw), 8*time.Second)
	if err != nil {
		return nil, err
	}
	if magic != "JSON" {
		return nil, fmt.Errorf("unexpected frame %q", magic)
	}
	var resp NodesResp
	if err := json.Unmarshal(payload, &resp); err != nil {
		return nil, err
	}
	if !resp.OK {
		return nil, errors.New(resp.Error)
	}
	return &resp, nil
}

func (c *Client) Find(keyword string) (*NodesResp, error) {
	magic, payload, err := c.Call("FIND\t"+sanitizeArg(keyword), 5*time.Second)
	if err != nil {
		return nil, err
	}
	if magic != "JSON" {
		return nil, fmt.Errorf("unexpected frame %q", magic)
	}
	var resp NodesResp
	if err := json.Unmarshal(payload, &resp); err != nil {
		return nil, err
	}
	if !resp.OK {
		return nil, errors.New(resp.Error)
	}
	return &resp, nil
}

// FindByRes 按 Android resource-id（完整 pkg:id/name 或短名 name）在可见控件树中查找节点。
func (c *Client) FindByRes(resID string) (*NodesResp, error) {
	resp, err := c.UI(false, false)
	if err != nil {
		return nil, err
	}
	target := strings.ToLower(strings.TrimSpace(resID))
	if i := strings.LastIndex(target, "/"); i >= 0 {
		target = target[i+1:]
	}
	matches := make([]Node, 0)
	if target != "" {
		for _, n := range resp.Nodes {
			if n.Res == "" {
				continue
			}
			r := strings.ToLower(n.Res)
			if r == target || strings.HasSuffix(r, "/"+target) || strings.Contains(r, target) {
				matches = append(matches, n)
			}
		}
	}
	resp.Nodes = matches
	resp.Count = len(matches)
	return resp, nil
}

func (c *Client) TapText(keyword string, index int, optional bool) (map[string]any, error) {
	return c.TapTextHold(keyword, index, optional, 8)
}

// TapTextHold 定位文字控件并以 holdMs 毫秒按下再抬起（默认 8ms 点击，~600-800ms 长按）。
func (c *Client) TapTextHold(keyword string, index int, optional bool, holdMs int) (map[string]any, error) {
	opt := 0
	if optional {
		opt = 1
	}
	if holdMs <= 0 {
		holdMs = 8
	}
	timeout := 6*time.Second + time.Duration(holdMs)*time.Millisecond
	return c.CallJSON(fmt.Sprintf("TAP_TEXT\t%s\t%d\t%d\t%d", sanitizeArg(keyword), index, opt, holdMs), timeout)
}

func (c *Client) WaitText(keyword string, timeoutMs int, doTap bool, index int) (map[string]any, error) {
	tapFlag := 0
	if doTap {
		tapFlag = 1
	}
	to := time.Duration(timeoutMs)*time.Millisecond + 3*time.Second
	return c.CallJSON(fmt.Sprintf("WAIT_TEXT\t%s\t%d\t%d\t%d", sanitizeArg(keyword), timeoutMs, tapFlag, index), to)
}

func (c *Client) WaitGone(keyword string, timeoutMs int) (map[string]any, error) {
	to := time.Duration(timeoutMs)*time.Millisecond + 3*time.Second
	return c.CallJSON(fmt.Sprintf("WAIT_GONE\t%s\t%d", sanitizeArg(keyword), timeoutMs), to)
}

func (c *Client) Shot(maxSize, quality int) ([]byte, error) {
	magic, payload, err := c.Call(fmt.Sprintf("SHOT\t%d\t%d", maxSize, quality), 8*time.Second)
	if err != nil {
		return nil, err
	}
	if magic == "JSON" {
		var m map[string]any
		_ = json.Unmarshal(payload, &m)
		errMsg, _ := m["error"].(string)
		return nil, fmt.Errorf("截屏失败: %s", errMsg)
	}
	if magic != "JPEG" {
		return nil, fmt.Errorf("unexpected shot frame %q", magic)
	}
	return payload, nil
}

func sanitizeArg(s string) string {
	return strings.NewReplacer("\t", " ", "\n", " ", "\r", "").Replace(s)
}
