package adb

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
)

const (
	// DefaultServerAddr 本机 ADB Server 默认监听地址（直连协议免 fork 子进程）
	DefaultServerAddr = "127.0.0.1:5037"
	// AppCacheTTL 应用索引缓存有效期
	AppCacheTTL = 24 * time.Hour
)

var urlSchemeRe = regexp.MustCompile(`^([a-zA-Z][a-zA-Z0-9+.\-]*):(.+)$`)

var blockedURLSchemes = map[string]bool{
	"javascript": true,
	"file":       true,
	"content":    true,
	"data":       true,
	"intent":     true,
}

func validateOpenURL(u string) error {
	m := urlSchemeRe.FindStringSubmatch(u)
	if m == nil {
		return fmt.Errorf("无效 URL（缺少 scheme 或内容）: %s", u)
	}
	if blockedURLSchemes[strings.ToLower(m[1])] {
		return fmt.Errorf("不支持的 URL scheme: %s", m[1])
	}
	return nil
}

func shellSingleQuote(s string) string {
	return "'" + strings.ReplaceAll(s, "'", `'\''`) + "'"
}

// Device 表示一个 ADB 设备条目。
type Device struct {
	Serial     string `json:"serial"`
	State      string `json:"state"`
	IsEmulator bool   `json:"is_emulator"`
	Meta       string `json:"meta"`
}

// AppCache 持久化记录手机可启动应用包名与主 Activity 映射。
type AppCache struct {
	Serial     string            `json:"serial"`
	UpdatedAt  int64             `json:"updated_at"`
	Activities map[string]string `json:"activities"` // pkg -> pkg/activity
}

// StateCache 记录上次成功连接的真机序列号与端口映射。
type StateCache struct {
	LastSerial   string `json:"last_serial"`
	LastWireless string `json:"last_wireless"`
	UpdatedAt    int64  `json:"updated_at"`
}

// BuiltinAliases 常用中文/英文 App 名称到包名映射。
var BuiltinAliases = map[string][]string{
	"微信":       {"com.tencent.mm"},
	"wechat":   {"com.tencent.mm"},
	"wx":       {"com.tencent.mm"},
	"qq":       {"com.tencent.mobileqq"},
	"qq邮箱":     {"com.tencent.androidqqmail"},
	"qqmail":   {"com.tencent.androidqqmail"},
	"邮箱":       {"com.tencent.androidqqmail"},
	"企业微信":     {"com.tencent.wework"},
	"钉钉":       {"com.alibaba.android.rimet"},
	"飞书":       {"com.ss.android.lark"},
	"soul":     {"cn.soulapp.android"},
	"天气":       {"com.vivo.weather", "com.miui.weather2", "com.coloros.weather2"},
	"设置":       {"com.android.settings"},
	"settings": {"com.android.settings"},
	"知乎":       {"com.zhihu.android"},
	"deepseek": {"com.deepseek.chat"},
	"kimi":     {"com.moonshot.kimichat"},
	"豆包":       {"com.larus.nova"},
	"wps":      {"cn.wps.moffice_eng"},
	"支付宝":      {"com.eg.android.AlipayGphone"},
	"淘宝":       {"com.taobao.taobao"},
	"京东":       {"com.jingdong.app.mall"},
	"拼多多":      {"com.xunmeng.pinduoduo"},
	"美团":       {"com.sankuai.meituan"},
	"高德":       {"com.autonavi.minimap"},
	"高德地图":     {"com.autonavi.minimap"},
	"抖音":       {"com.ss.android.ugc.aweme"},
	"抖音精选":     {"com.ss.android.ugc.aweme.lite", "com.ss.android.yumme.video"},
	"快手":       {"com.smile.gifmaker"},
	"b站":       {"tv.danmaku.bili"},
	"哔哩哔哩":     {"tv.danmaku.bili"},
	"bilibili": {"tv.danmaku.bili"},
	"网易云":      {"com.netease.cloudmusic"},
	"网易云音乐":    {"com.netease.cloudmusic"},
	"qq音乐":     {"com.tencent.qqmusic"},
	"微博":       {"com.sina.weibo"},
	"小红书":      {"com.xingin.xhs"},
	"夸克":       {"com.quark.browser"},
	"百度":       {"com.baidu.searchbox"},
	"chrome":   {"com.android.chrome"},
	"腾讯会议":     {"com.tencent.wemeet.app"},
	"微信读书":     {"com.tencent.weread"},
	"boss直聘":   {"com.hpbr.bosszhipin"},
	"keep":     {"com.gotokeep.keep"},
	"扫描全能王":    {"com.intsig.camscanner"},
	"东方财富":     {"com.eastmoney.android.berlin"},
	"同花顺":      {"com.hexin.plat.android"},
	"雪球":       {"com.xueqiu.android"},
	"manina":   {"ai.manina.agent", "ai.manina.agent.debug"},
	"相册":       {"com.vivo.gallery", "com.android.gallery3d"},
	"相机":       {"com.android.camera"},
	"日历":       {"com.bbk.calendar", "com.android.calendar"},
	"时钟":       {"com.android.BBKClock", "com.android.deskclock"},
	"计算器":      {"com.android.bbkcalculator", "com.android.calculator2"},
}

// Client 通过原生 ADB Server 协议（127.0.0.1:5037）通信，零 fork 开销。
type Client struct {
	Addr     string
	CacheDir string
}

// NewClient 创建 ADB 协议客户端。
func NewClient() *Client {
	home, _ := os.UserHomeDir()
	cacheDir := filepath.Join(home, ".cache", "phone-turbo")
	_ = os.MkdirAll(cacheDir, 0o755)
	return &Client{
		Addr:     DefaultServerAddr,
		CacheDir: cacheDir,
	}
}

func (c *Client) dial(timeout time.Duration) (net.Conn, error) {
	conn, err := net.DialTimeout("tcp", c.Addr, timeout)
	if err == nil {
		return conn, nil
	}
	// ADB Server 未启动时自动拉起一次
	_ = exec.Command("adb", "start-server").Run()
	return net.DialTimeout("tcp", c.Addr, timeout)
}

func sendPacket(conn net.Conn, payload string) error {
	header := fmt.Sprintf("%04x%s", len(payload), payload)
	_, err := io.WriteString(conn, header)
	return err
}

func readStatus(conn net.Conn) error {
	var st [4]byte
	if _, err := io.ReadFull(conn, st[:]); err != nil {
		return err
	}
	if string(st[:]) == "OKAY" {
		return nil
	}
	if string(st[:]) == "FAIL" {
		msg, _ := readLengthPrefixed(conn)
		return fmt.Errorf("adb server FAIL: %s", msg)
	}
	return fmt.Errorf("adb protocol unexpected status: %q", string(st[:]))
}

func readLengthPrefixed(conn net.Conn) (string, error) {
	var lenBuf [4]byte
	if _, err := io.ReadFull(conn, lenBuf[:]); err != nil {
		return "", err
	}
	n, err := strconv.ParseInt(string(lenBuf[:]), 16, 32)
	if err != nil {
		return "", err
	}
	if n <= 0 {
		return "", nil
	}
	buf := make([]byte, n)
	if _, err := io.ReadFull(conn, buf); err != nil {
		return "", err
	}
	return string(buf), nil
}

// HostQuery 向 ADB Server 发送单次 host:* 查询并返回结果文本。
func (c *Client) HostQuery(cmd string, timeout time.Duration) (string, error) {
	conn, err := c.dial(minDur(timeout, 2*time.Second))
	if err != nil {
		return "", err
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(timeout))
	if err := sendPacket(conn, cmd); err != nil {
		return "", err
	}
	if err := readStatus(conn); err != nil {
		return "", err
	}
	return readLengthPrefixed(conn)
}

// HostAction 向 ADB Server 发送不返回长度体的控制指令（如 forward/connect）。
func (c *Client) HostAction(cmd string, timeout time.Duration) (string, error) {
	conn, err := c.dial(minDur(timeout, 2*time.Second))
	if err != nil {
		return "", err
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(timeout))
	if err := sendPacket(conn, cmd); err != nil {
		return "", err
	}
	if err := readStatus(conn); err != nil {
		return "", err
	}
	// 部分 host-serial 指令还会返回第二段 OKAY
	_ = conn.SetReadDeadline(time.Now().Add(80 * time.Millisecond))
	rest, _ := io.ReadAll(conn)
	return strings.TrimSpace(string(rest)), nil
}

// Devices 毫秒级获取当前所有 ADB 设备列表（直连 5037 协议，免 fork adb）。
func (c *Client) Devices() ([]Device, error) {
	raw, err := c.HostQuery("host:devices-l", 3*time.Second)
	if err != nil {
		return nil, err
	}
	var devs []Device
	for _, line := range strings.Split(raw, "\n") {
		line = strings.TrimSpace(line)
		if line == "" {
			continue
		}
		fields := strings.Fields(line)
		if len(fields) < 2 {
			continue
		}
		serial, state := fields[0], fields[1]
		meta := strings.Join(fields[2:], " ")
		isEmu := strings.HasPrefix(serial, "emulator-") || strings.Contains(meta, "sdk_phone")
		devs = append(devs, Device{
			Serial:     serial,
			State:      state,
			IsEmulator: isEmu,
			Meta:       meta,
		})
	}
	return devs, nil
}

// PickSerial 选择在线真机序列号（自动跳过 emulator-*；优先无线设备）。
func (c *Client) PickSerial(explicit string) (string, error) {
	if explicit != "" {
		return explicit, nil
	}
	if env := os.Getenv("PHONE_ADB_SERIAL"); env != "" {
		return env, nil
	}
	if env := os.Getenv("ANDROID_SERIAL"); env != "" {
		return env, nil
	}
	devs, err := c.Devices()
	if err != nil {
		return "", err
	}
	var realDevs []Device
	for _, d := range devs {
		if d.State == "device" && !d.IsEmulator {
			realDevs = append(realDevs, d)
		}
	}
	if len(realDevs) == 0 {
		// 尝试快速直连上次记忆的无线地址（200ms 快速自愈）
		if st := c.LoadState(); st.LastWireless != "" {
			if ok := quickConnect(st.LastWireless, 350*time.Millisecond); ok {
				return st.LastWireless, nil
			}
		}
		return "", errors.New("未检测到在线安卓真机 ADB（已自动跳过 emulator-*）。请运行 `phone-turbo reconnect` 或插 USB 运行 `phone-turbo wifi-adb`")
	}
	for _, d := range realDevs {
		if strings.Contains(d.Serial, ":") {
			c.SaveState(d.Serial)
			return d.Serial, nil
		}
	}
	c.SaveState(realDevs[0].Serial)
	return realDevs[0].Serial, nil
}

// Shell 通过原生 ADB Server 协议执行手机 shell 命令（零 adb 进程 fork）。
func (c *Client) Shell(serial, command string, timeout time.Duration) (string, error) {
	conn, err := c.dial(minDur(timeout, 2*time.Second))
	if err != nil {
		return "", err
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(timeout))

	if err := sendPacket(conn, "host:transport:"+serial); err != nil {
		return "", err
	}
	if err := readStatus(conn); err != nil {
		return "", err
	}
	if err := sendPacket(conn, "shell:"+command); err != nil {
		return "", err
	}
	if err := readStatus(conn); err != nil {
		return "", err
	}
	data, err := io.ReadAll(conn)
	if err != nil {
		return "", err
	}
	return string(data), nil
}

// ShellRaw 执行二进制命令（如 exec:screencap -p，不经过 PTY 换行转换）。
func (c *Client) ExecRaw(serial, command string, timeout time.Duration) ([]byte, error) {
	conn, err := c.dial(minDur(timeout, 2*time.Second))
	if err != nil {
		return nil, err
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(timeout))

	if err := sendPacket(conn, "host:transport:"+serial); err != nil {
		return nil, err
	}
	if err := readStatus(conn); err != nil {
		return nil, err
	}
	if err := sendPacket(conn, "exec:"+command); err != nil {
		return nil, err
	}
	if err := readStatus(conn); err != nil {
		return nil, err
	}
	return io.ReadAll(conn)
}

// OpenURL 在手机上用系统默认浏览器/对应 App 打开 URL 或 deep link（POSIX 单引号转义防 shell 注入）。
func (c *Client) OpenURL(serial, rawURL string, timeout time.Duration) (string, error) {
	u := strings.TrimSpace(rawURL)
	if err := validateOpenURL(u); err != nil {
		return "", err
	}
	out, err := c.Shell(serial, "am start -a android.intent.action.VIEW -d "+shellSingleQuote(u), timeout)
	if err != nil {
		return "", err
	}
	if strings.Contains(out, "Error") || strings.Contains(out, "Exception") {
		return out, fmt.Errorf("打开 URL 失败: %s", strings.TrimSpace(out))
	}
	return strings.TrimSpace(out), nil
}

// Logcat 拉取设备日志最后 lines 行并可按关键字（大小写不敏感）过滤；clear=true 时清空日志缓冲。
func (c *Client) Logcat(serial string, lines int, filter string, clear bool, timeout time.Duration) ([]string, error) {
	if clear {
		_, err := c.Shell(serial, "logcat -c", 3*time.Second)
		return nil, err
	}
	if lines <= 0 {
		lines = 200
	}
	if lines > 2000 {
		lines = 2000
	}
	out, err := c.Shell(serial, fmt.Sprintf("logcat -d -t %d -v threadtime", lines), timeout)
	if err != nil {
		return nil, err
	}
	lf := strings.ToLower(strings.TrimSpace(filter))
	result := make([]string, 0, lines)
	for _, line := range strings.Split(out, "\n") {
		line = strings.TrimRight(line, "\r")
		if strings.TrimSpace(line) == "" {
			continue
		}
		if lf != "" && !strings.Contains(strings.ToLower(line), lf) {
			continue
		}
		result = append(result, line)
	}
	return result, nil
}

var pkgNameRe = regexp.MustCompile(`^[A-Za-z0-9_]+(\.[A-Za-z0-9_]+)+$`)

func validatePackageName(pkg string) error {
	if !pkgNameRe.MatchString(pkg) {
		return fmt.Errorf("无效包名: %q", pkg)
	}
	return nil
}

// ManageApp 执行应用管理操作：stop(强制停止) / clear(清除数据) / uninstall(卸载)。
func (c *Client) ManageApp(serial, action, pkg string, timeout time.Duration) (string, error) {
	if err := validatePackageName(pkg); err != nil {
		return "", err
	}
	var cmd string
	switch action {
	case "stop":
		cmd = "am force-stop " + pkg
	case "clear":
		cmd = "pm clear " + pkg
	case "uninstall":
		cmd = "pm uninstall " + pkg
	default:
		return "", fmt.Errorf("不支持的应用操作: %s", action)
	}
	out, err := c.Shell(serial, cmd, timeout)
	if err != nil {
		return "", err
	}
	o := strings.TrimSpace(out)
	if strings.Contains(o, "Failure") || strings.Contains(o, "Exception") {
		return o, fmt.Errorf("操作失败: %s", o)
	}
	return o, nil
}

// InstallAPK 通过 adb install -r 安装/覆盖安装本地 APK。
func (c *Client) InstallAPK(serial, apkPath string, timeout time.Duration) (string, error) {
	st, err := os.Stat(apkPath)
	if err != nil {
		return "", fmt.Errorf("APK 不存在: %w", err)
	}
	if st.IsDir() {
		return "", fmt.Errorf("需要 APK 文件而非目录: %s", apkPath)
	}
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()
	out, err := exec.CommandContext(ctx, "adb", "-s", serial, "install", "-r", apkPath).CombinedOutput()
	s := strings.TrimSpace(string(out))
	if err != nil || strings.Contains(s, "Failure") {
		return s, fmt.Errorf("adb install 失败: %s", s)
	}
	return s, nil
}

// PullFile 从设备拉取文件到本机路径（自动创建父目录）。
func (c *Client) PullFile(serial, remotePath, localPath string, timeout time.Duration) error {
	_ = os.MkdirAll(filepath.Dir(localPath), 0o755)
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()
	out, err := exec.CommandContext(ctx, "adb", "-s", serial, "pull", remotePath, localPath).CombinedOutput()
	if err != nil {
		return fmt.Errorf("adb pull 失败: %v (%s)", err, strings.TrimSpace(string(out)))
	}
	return nil
}

// ScreenRecord 调用设备 screenrecord 录制 seconds 秒 MP4 并拉回本地 outPath。
func (c *Client) ScreenRecord(serial string, seconds, bitRate int, outPath string) (map[string]any, error) {
	if seconds <= 0 {
		seconds = 5
	}
	if seconds > 180 {
		seconds = 180
	}
	if bitRate <= 0 {
		bitRate = 4000000
	}
	if outPath == "" {
		outPath = "/tmp/phone-screen.mp4"
	}
	remote := "/data/local/tmp/pt_screenrecord.mp4"
	_, _ = c.Shell(serial, "rm -f "+remote, 3*time.Second)
	cmd := fmt.Sprintf("screenrecord --time-limit %d --bit-rate %d %s", seconds, bitRate, remote)
	if _, err := c.Shell(serial, cmd, time.Duration(seconds)*time.Second+12*time.Second); err != nil {
		return nil, fmt.Errorf("screenrecord 失败: %w", err)
	}
	if err := c.PullFile(serial, remote, outPath, 60*time.Second); err != nil {
		return nil, err
	}
	_, _ = c.Shell(serial, "rm -f "+remote, 3*time.Second)
	st, err := os.Stat(outPath)
	if err != nil {
		return nil, err
	}
	if st.Size() < 100 {
		return nil, fmt.Errorf("录屏文件为空（size=%d）", st.Size())
	}
	return map[string]any{
		"ok":       true,
		"path":     outPath,
		"size_kb":  float64(int(float64(st.Size())/102.4)) / 10.0,
		"seconds":  seconds,
		"bit_rate": bitRate,
	}, nil
}

// Forward 建立本机 TCP 到手机端 localabstract 套接字的端口转发。
func (c *Client) Forward(serial string, localPort int, remoteAbstract string) error {
	cmd := fmt.Sprintf("host-serial:%s:forward:tcp:%d;localabstract:%s", serial, localPort, remoteAbstract)
	conn, err := c.dial(2 * time.Second)
	if err != nil {
		return err
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(3 * time.Second))
	if err := sendPacket(conn, cmd); err != nil {
		return err
	}
	if err := readStatus(conn); err != nil {
		return err
	}
	// forward 协议成功时再读一次 OKAY（兼容老/新版 adb）
	_ = conn.SetReadDeadline(time.Now().Add(150 * time.Millisecond))
	var st [4]byte
	if _, err := io.ReadFull(conn, st[:]); err == nil && string(st[:]) == "FAIL" {
		msg, _ := readLengthPrefixed(conn)
		return fmt.Errorf("adb forward FAIL: %s", msg)
	}
	return nil
}

// PushFile 推送本地文件到手机路径（走 adb push 保证大文件协议兼容）。
func (c *Client) PushFile(serial, localPath, remotePath string) error {
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, "adb", "-s", serial, "push", localPath, remotePath)
	out, err := cmd.CombinedOutput()
	if err != nil {
		return fmt.Errorf("adb push 失败: %v (%s)", err, strings.TrimSpace(string(out)))
	}
	return nil
}

// ReconnectResult 自动扫描重连结果。
type ReconnectResult struct {
	OK          bool                `json:"ok"`
	Subnet      string              `json:"subnet"`
	LocalIP     string              `json:"local_ip"`
	FastPath    bool                `json:"fast_path"`
	Hits        []string            `json:"hits"`
	Connected   []map[string]string `json:"connected"`
	RealDevices []Device            `json:"real_devices"`
	ElapsedMs   int64               `json:"elapsed_ms"`
}

// Reconnect 亚秒级跨网段自动扫描重连无线 ADB（先 200ms 试上次 IP，失败 254 并发扫 /24）。
func (c *Client) Reconnect() (*ReconnectResult, error) {
	t0 := time.Now()
	// 清理 offline 残留设备
	if devs, err := c.Devices(); err == nil {
		for _, d := range devs {
			if d.State == "offline" && strings.Contains(d.Serial, ":") {
				_ = exec.Command("adb", "disconnect", d.Serial).Run()
			}
		}
	}

	localIP, err := detectLocalLANIP()
	if err != nil {
		return nil, err
	}
	parts := strings.Split(localIP, ".")
	prefix := strings.Join(parts[:3], ".")

	res := &ReconnectResult{
		Subnet:  prefix + ".0/24",
		LocalIP: localIP,
	}

	// 快速路径：若上次记忆的无线 IP 在同一网段，优先 200ms 直连探测
	if st := c.LoadState(); st.LastWireless != "" && strings.HasPrefix(st.LastWireless, prefix+".") {
		host := strings.Split(st.LastWireless, ":")[0]
		if probeTCP(host, 5555, 220*time.Millisecond) {
			out, _ := exec.Command("adb", "connect", st.LastWireless).CombinedOutput()
			res.FastPath = true
			res.Hits = []string{host}
			res.Connected = append(res.Connected, map[string]string{
				"addr": st.LastWireless,
				"out":  strings.TrimSpace(string(out)),
			})
			res.RealDevices = c.realOnlineDevices()
			if len(res.RealDevices) > 0 {
				res.OK = true
				res.ElapsedMs = time.Since(t0).Milliseconds()
				return res, nil
			}
		}
	}

	// 全网段 254 并发扫描 5555 端口（约 300ms 完成）
	var mu sync.Mutex
	var wg sync.WaitGroup
	var hits []string
	for i := 1; i <= 254; i++ {
		ip := fmt.Sprintf("%s.%d", prefix, i)
		if ip == localIP {
			continue
		}
		wg.Add(1)
		go func(target string) {
			defer wg.Done()
			if probeTCP(target, 5555, 320*time.Millisecond) {
				mu.Lock()
				hits = append(hits, target)
				mu.Unlock()
			}
		}(ip)
	}
	wg.Wait()
	sort.Strings(hits)
	res.Hits = hits

	for _, ip := range hits {
		addr := ip + ":5555"
		ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
		out, _ := exec.CommandContext(ctx, "adb", "connect", addr).CombinedOutput()
		cancel()
		res.Connected = append(res.Connected, map[string]string{
			"addr": addr,
			"out":  strings.TrimSpace(string(out)),
		})
	}
	res.RealDevices = c.realOnlineDevices()
	if len(res.RealDevices) > 0 {
		res.OK = true
		for _, d := range res.RealDevices {
			if strings.Contains(d.Serial, ":") {
				c.SaveState(d.Serial)
				break
			}
		}
	}
	res.ElapsedMs = time.Since(t0).Milliseconds()
	return res, nil
}

// SetupWifiADB 将 USB 真机一键切换为无线 ADB (5555)。
func (c *Client) SetupWifiADB(explicit string) (map[string]any, error) {
	devs, err := c.Devices()
	if err != nil {
		return nil, err
	}
	serial := explicit
	if serial == "" {
		for _, d := range devs {
			if d.State == "device" && !d.IsEmulator && !strings.Contains(d.Serial, ":") {
				serial = d.Serial
				break
			}
		}
	}
	if serial == "" {
		return nil, errors.New("未检测到 USB 连接的安卓真机。请插 USB 线并允许「USB 调试」后重试")
	}
	ipOut, err := c.Shell(serial, "ip -f inet addr show wlan0", 5*time.Second)
	if err != nil {
		return nil, err
	}
	re := regexp.MustCompile(`inet (\d+\.\d+\.\d+\.\d+)/`)
	m := re.FindStringSubmatch(ipOut)
	if len(m) < 2 {
		return nil, fmt.Errorf("未在 wlan0 获取到手机 IP: %s", strings.TrimSpace(ipOut))
	}
	ip := m[1]
	_ = exec.Command("adb", "-s", serial, "tcpip", "5555").Run()
	time.Sleep(1200 * time.Millisecond)
	addr := ip + ":5555"
	out, _ := exec.Command("adb", "connect", addr).CombinedOutput()
	outStr := strings.TrimSpace(string(out))
	ok := strings.Contains(strings.ToLower(outStr), "connected")
	if ok {
		c.SaveState(addr)
	}
	return map[string]any{
		"ok":              ok,
		"usb_serial":      serial,
		"wireless_serial": addr,
		"output":          outStr,
	}, nil
}

// ======================== App 缓存与 0.1s 瞬开 ========================

func (c *Client) appCachePath(serial string) string {
	safe := strings.NewReplacer(":", "_", "/", "_", ".", "_").Replace(serial)
	return filepath.Join(c.CacheDir, "apps_"+safe+".json")
}

// LoadOrRefreshAppCache 读取或刷新手机上全部桌面可启动 App 的主 Activity 索引。
func (c *Client) LoadOrRefreshAppCache(serial string, force bool) (*AppCache, error) {
	path := c.appCachePath(serial)
	if !force {
		if raw, err := os.ReadFile(path); err == nil {
			var cache AppCache
			if json.Unmarshal(raw, &cache) == nil && len(cache.Activities) > 0 {
				if time.Since(time.Unix(cache.UpdatedAt, 0)) < AppCacheTTL {
					return &cache, nil
				}
			}
		}
	}
	// 单条命令 ~140ms 拉回全部桌面可启动应用包名与主 Activity
	out, err := c.Shell(serial, "cmd package query-activities -a android.intent.action.MAIN -c android.intent.category.LAUNCHER --brief", 8*time.Second)
	if err != nil {
		return nil, err
	}
	acts := make(map[string]string, 256)
	for _, line := range strings.Split(out, "\n") {
		line = strings.TrimSpace(line)
		if !strings.Contains(line, "/") || strings.Contains(line, " ") || strings.HasPrefix(line, "Activity") {
			continue
		}
		idx := strings.IndexByte(line, '/')
		if idx <= 0 {
			continue
		}
		pkg := line[:idx]
		if _, exists := acts[pkg]; !exists {
			acts[pkg] = line
		}
	}
	cache := &AppCache{
		Serial:     serial,
		UpdatedAt:  time.Now().Unix(),
		Activities: acts,
	}
	if b, err := json.MarshalIndent(cache, "", "  "); err == nil {
		_ = os.WriteFile(path, b, 0o644)
	}
	return cache, nil
}

// ResolveApp 将中文名、别名或包名子串快速解析为 (package, component)。
func (c *Client) ResolveApp(serial, query string) (pkg string, component string, cacheHit bool, err error) {
	q := strings.TrimSpace(query)
	cache, cacheErr := c.LoadOrRefreshAppCache(serial, false)
	if cacheErr == nil && cache != nil {
		if comp, ok := matchInCache(q, cache.Activities); ok {
			p := comp[:strings.IndexByte(comp, '/')]
			return p, comp, true, nil
		}
		// 缓存未命中时刷新一次（以防刚新装 App）
		if fresh, err2 := c.LoadOrRefreshAppCache(serial, true); err2 == nil {
			if comp, ok := matchInCache(q, fresh.Activities); ok {
				p := comp[:strings.IndexByte(comp, '/')]
				return p, comp, false, nil
			}
		}
	}
	// 直接传包名兜底
	if strings.Contains(q, ".") && !strings.Contains(q, " ") {
		return q, "", false, nil
	}
	return "", "", false, fmt.Errorf("未找到匹配的 App: %q（可运行 `phone-turbo apps --refresh` 检查已装列表）", query)
}

func matchInCache(query string, acts map[string]string) (string, bool) {
	if comp, ok := acts[query]; ok {
		return comp, true
	}
	key := strings.ToLower(query)
	if candidates, ok := BuiltinAliases[key]; ok {
		for _, cand := range candidates {
			if comp, exists := acts[cand]; exists {
				return comp, true
			}
		}
	}
	// 子串模糊匹配（按字典序稳定返回）
	var matches []string
	for pkg := range acts {
		if strings.Contains(strings.ToLower(pkg), key) {
			matches = append(matches, pkg)
		}
	}
	if len(matches) > 0 {
		sort.Strings(matches)
		return acts[matches[0]], true
	}
	return "", false
}

// OpenApp 单条 ADB 协议命令极速直启 App（命中本地缓存免 pm list / resolve-activity）。
func (c *Client) OpenApp(serial, query string, waitLaunch bool) (map[string]any, error) {
	t0 := time.Now()
	pkg, comp, cacheHit, err := c.ResolveApp(serial, query)
	if err != nil {
		return nil, err
	}
	if comp != "" {
		flag := ""
		if waitLaunch {
			flag = "-W "
		}
		out, err := c.Shell(serial, fmt.Sprintf("am start %s-n %s", flag, comp), 8*time.Second)
		if err == nil && !strings.Contains(out, "Error") && !strings.Contains(out, "Exception") {
			return map[string]any{
				"ok":         true,
				"package":    pkg,
				"component":  comp,
				"cache_hit":  cacheHit,
				"elapsed_ms": time.Since(t0).Milliseconds(),
			}, nil
		}
	}
	// 兜底 monkey 启动
	out, err := c.Shell(serial, fmt.Sprintf("monkey -p %s -c android.intent.category.LAUNCHER 1", pkg), 8*time.Second)
	if err != nil {
		return nil, err
	}
	return map[string]any{
		"ok":         !strings.Contains(out, "No activities found"),
		"package":    pkg,
		"method":     "monkey",
		"cache_hit":  cacheHit,
		"elapsed_ms": time.Since(t0).Milliseconds(),
	}, nil
}

// ======================== 状态缓存与网络探测 ========================

func (c *Client) statePath() string {
	return filepath.Join(c.CacheDir, "state.json")
}

func (c *Client) LoadState() StateCache {
	var st StateCache
	if b, err := os.ReadFile(c.statePath()); err == nil {
		_ = json.Unmarshal(b, &st)
	}
	return st
}

func (c *Client) SaveState(serial string) {
	st := c.LoadState()
	st.LastSerial = serial
	if strings.Contains(serial, ":") {
		st.LastWireless = serial
	}
	st.UpdatedAt = time.Now().Unix()
	if b, err := json.MarshalIndent(st, "", "  "); err == nil {
		_ = os.WriteFile(c.statePath(), b, 0o644)
	}
}

func (c *Client) realOnlineDevices() []Device {
	devs, err := c.Devices()
	if err != nil {
		return nil
	}
	var out []Device
	for _, d := range devs {
		if d.State == "device" && !d.IsEmulator {
			out = append(out, d)
		}
	}
	return out
}

func quickConnect(addr string, timeout time.Duration) bool {
	host := strings.Split(addr, ":")[0]
	if !probeTCP(host, 5555, timeout) {
		return false
	}
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	out, _ := exec.CommandContext(ctx, "adb", "connect", addr).CombinedOutput()
	return strings.Contains(strings.ToLower(string(out)), "connected")
}

func probeTCP(ip string, port int, timeout time.Duration) bool {
	conn, err := net.DialTimeout("tcp", fmt.Sprintf("%s:%d", ip, port), timeout)
	if err != nil {
		return false
	}
	_ = conn.Close()
	return true
}

func detectLocalLANIP() (string, error) {
	// 优先遍历系统物理网卡，避开 198.18.x (Clash TUN) / 100.x (CGNAT/VPN) / loopback
	ifaces, err := net.Interfaces()
	if err == nil {
		preferred := []string{"en0", "en1", "en2"}
		for _, name := range preferred {
			for _, ifc := range ifaces {
				if ifc.Name != name || (ifc.Flags&net.FlagUp) == 0 {
					continue
				}
				if ip := firstLANv4(ifc); ip != "" {
					return ip, nil
				}
			}
		}
		for _, ifc := range ifaces {
			if (ifc.Flags&net.FlagUp) == 0 || (ifc.Flags&net.FlagLoopback) != 0 {
				continue
			}
			if ip := firstLANv4(ifc); ip != "" {
				return ip, nil
			}
		}
	}
	// 兜底 UDP 探测
	conn, err := net.DialTimeout("udp", "223.5.5.5:53", time.Second)
	if err != nil {
		return "", errors.New("无法检测 Mac 当前局域网 IP，请确认已连 Wi-Fi")
	}
	defer conn.Close()
	ip := conn.LocalAddr().(*net.UDPAddr).IP.String()
	return ip, nil
}

func firstLANv4(ifc net.Interface) string {
	addrs, err := ifc.Addrs()
	if err != nil {
		return ""
	}
	for _, a := range addrs {
		ipNet, ok := a.(*net.IPNet)
		if !ok {
			continue
		}
		v4 := ipNet.IP.To4()
		if v4 == nil || v4.IsLoopback() {
			continue
		}
		s := v4.String()
		if strings.HasPrefix(s, "198.18.") || strings.HasPrefix(s, "169.254.") || strings.HasPrefix(s, "100.") {
			continue
		}
		if v4[0] == 192 || v4[0] == 10 || (v4[0] == 172 && v4[1] >= 16 && v4[1] <= 31) {
			return s
		}
	}
	return ""
}

func minDur(a, b time.Duration) time.Duration {
	if a < b {
		return a
	}
	return b
}
