package esp32

import (
	"bufio"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"time"

	"phone-turbo/internal/omni"
)

// Client 直连 ESP32-Omni HTTP BLE HID 通道（优先）或旧版 esp32agent daemon Unix Socket。
type Client struct {
	SockPath string
	Omni     *omni.Client
}

// NewClient 创建 ESP32-S3 物理蓝牙触控笔客户端。
func NewClient() *Client {
	home, _ := os.UserHomeDir()
	return &Client{
		SockPath: filepath.Join(home, "Library", "Application Support", "esp32agent", "daemon.sock"),
		Omni:     omni.NewClient(""),
	}
}

// InfoQuick 350ms 快速探活（优先探测 ESP32-Omni BLE HID，兼容旧版 esp32agent）。
func (c *Client) InfoQuick() map[string]any {
	if c.Omni != nil {
		if st, err := c.Omni.HidTimeout(map[string]string{"action": "status"}, 350*time.Millisecond); err == nil {
			conn, _ := st["connected"].(bool)
			status := "standby"
			if conn {
				status = "online"
			}
			return map[string]any{
				"status":    status,
				"mode":      "esp32-omni-hid",
				"host":      c.Omni.Host,
				"connected": conn,
				"hid":       st,
			}
		}
	}
	if _, err := os.Stat(c.SockPath); err != nil {
		return map[string]any{
			"status": "offline",
			"hint":   "ESP32-Omni 与 esp32agent 均不可达",
		}
	}
	res, err := c.rpcSocket(map[string]any{"cmd": "info"}, 100*time.Millisecond)
	if err != nil {
		return map[string]any{
			"status": "offline",
			"error":  err.Error(),
			"hint":   "若需恢复 ESP32 物理蓝牙触控笔，请检查 ESP32 Wi-Fi 与蓝牙配对状态",
		}
	}
	return res
}

// RPC 向 ESP32-S3 发送物理操控指令（tap / swipe / button / keys / text / info），优先经 ESP32-Omni /api/hid。
func (c *Client) RPC(payload map[string]any, timeout time.Duration) (map[string]any, error) {
	if c.Omni != nil {
		if res, err := c.rpcOmniHid(payload, timeout); err == nil {
			return res, nil
		}
	}
	if _, err := os.Stat(c.SockPath); err == nil {
		if res, err := c.rpcSocket(payload, timeout); err == nil {
			return res, nil
		}
	}
	return c.fallbackCLI(payload)
}

func (c *Client) rpcOmniHid(payload map[string]any, timeout time.Duration) (map[string]any, error) {
	cmdName, _ := payload["cmd"].(string)
	hidTimeout := timeout
	if hidTimeout <= 0 {
		hidTimeout = 5 * time.Second
	}
	wrap := func(res map[string]any, err error) (map[string]any, error) {
		if err != nil {
			return nil, err
		}
		if ok, _ := res["ok"].(bool); ok {
			res["status"] = "ok"
		}
		return res, nil
	}
	scaleX, scaleY := toFloat(payload["width"]), toFloat(payload["height"])
	if scaleX <= 0 {
		scaleX = 10000.0
	}
	if scaleY <= 0 {
		scaleY = 10000.0
	}
	switch cmdName {
	case "info":
		return wrap(c.Omni.HidTimeout(map[string]string{"action": "status"}, hidTimeout))
	case "tap":
		pts := toFloats(payload["pts"])
		if len(pts) < 2 {
			return nil, fmt.Errorf("tap 缺少坐标")
		}
		nx, ny := pts[0]/scaleX, pts[1]/scaleY
		if pts[0] <= 1.0 && pts[1] <= 1.0 {
			nx, ny = pts[0], pts[1]
		}
		params := map[string]string{"action": "tap", "nx": fmt.Sprintf("%.4f", nx), "ny": fmt.Sprintf("%.4f", ny)}
		if hold := toFloat(payload["hold_ms"]); hold > 0 {
			params["hold_ms"] = fmt.Sprintf("%d", int(hold))
		}
		return wrap(c.Omni.HidTimeout(params, hidTimeout))
	case "swipe":
		pts := toFloats(payload["pts"])
		if len(pts) < 4 {
			return nil, fmt.Errorf("swipe 缺少坐标")
		}
		sx, sy := scaleX, scaleY
		if pts[0] <= 1.0 && pts[1] <= 1.0 && pts[2] <= 1.0 && pts[3] <= 1.0 {
			sx, sy = 1.0, 1.0
		}
		params := map[string]string{
			"action": "swipe",
			"nx1":    fmt.Sprintf("%.4f", pts[0]/sx),
			"ny1":    fmt.Sprintf("%.4f", pts[1]/sy),
			"nx2":    fmt.Sprintf("%.4f", pts[2]/sx),
			"ny2":    fmt.Sprintf("%.4f", pts[3]/sy),
		}
		if dur := toFloat(payload["dur_ms"]); dur > 0 {
			params["dur_ms"] = fmt.Sprintf("%d", int(dur))
		}
		return wrap(c.Omni.HidTimeout(params, hidTimeout))
	case "button", "keys":
		k := strings.ToLower(strings.TrimSpace(fmt.Sprint(payload["text"])))
		actMap := map[string]string{
			"home": "home", "back": "back", "esc": "back", "enter": "enter",
			"recent": "recent", "vol_up": "vol_up", "volume_up": "vol_up",
			"vol_down": "vol_down", "volume_down": "vol_down", "play": "play",
		}
		act, ok := actMap[k]
		if !ok {
			return nil, fmt.Errorf("不支持的按键: %s", k)
		}
		return wrap(c.Omni.HidTimeout(map[string]string{"action": act}, hidTimeout))
	case "text":
		return wrap(c.Omni.HidTimeout(map[string]string{"action": "text", "text": fmt.Sprint(payload["text"])}, hidTimeout))
	default:
		return nil, fmt.Errorf("不支持的 omni hid 命令: %s", cmdName)
	}
}

func (c *Client) rpcSocket(payload map[string]any, timeout time.Duration) (map[string]any, error) {
	conn, err := net.DialTimeout("unix", c.SockPath, timeout)
	if err != nil {
		return nil, err
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(timeout))
	raw, err := json.Marshal(payload)
	if err != nil {
		return nil, err
	}
	if _, err := conn.Write(append(raw, '\n')); err != nil {
		return nil, err
	}
	line, err := bufio.NewReader(conn).ReadString('\n')
	if err != nil && len(line) == 0 {
		return nil, err
	}
	var out map[string]any
	if err := json.Unmarshal([]byte(strings.TrimSpace(line)), &out); err != nil {
		return nil, err
	}
	return out, nil
}

func (c *Client) fallbackCLI(payload map[string]any) (map[string]any, error) {
	cmdName, _ := payload["cmd"].(string)
	var args []string
	switch cmdName {
	case "tap":
		pts := toFloats(payload["pts"])
		args = []string{"io", "tap", fmt.Sprintf("%d,%d", int(pts[0]), int(pts[1]))}
	case "swipe":
		pts := toFloats(payload["pts"])
		args = []string{"io", "swipe", fmt.Sprintf("%d,%d,%d,%d", int(pts[0]), int(pts[1]), int(pts[2]), int(pts[3]))}
	case "button":
		args = []string{"io", "button", fmt.Sprint(payload["text"])}
	case "keys":
		args = []string{"io", "keys", fmt.Sprint(payload["text"])}
	case "text":
		args = []string{"io", "text", fmt.Sprint(payload["text"])}
	case "info":
		args = []string{"device", "info"}
	default:
		return nil, fmt.Errorf("不支持的 esp32 回退命令: %s", cmdName)
	}
	out, err := exec.Command("esp32agent", args...).CombinedOutput()
	text := strings.TrimSpace(string(out))
	if strings.HasPrefix(text, "{") {
		var m map[string]any
		if json.Unmarshal([]byte(text), &m) == nil {
			return m, nil
		}
	}
	if err != nil {
		return nil, fmt.Errorf("esp32agent 失败: %s（若报蓝牙 timeout on Connect，请开关一次 macOS 蓝牙或改用默认引擎）", text)
	}
	return map[string]any{"status": "ok", "raw": text}, nil
}

func toFloats(v any) []float64 {
	if s, ok := v.([]float64); ok {
		return s
	}
	return nil
}

func toFloat(v any) float64 {
	switch n := v.(type) {
	case float64:
		return n
	case int:
		return float64(n)
	case int64:
		return float64(n)
	default:
		return 0
	}
}
