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
)

// Client 直连 esp32agent daemon Unix Socket（免启动 CLI 进程）。
type Client struct {
	SockPath string
}

// NewClient 创建 ESP32-S3 物理蓝牙触控笔客户端。
func NewClient() *Client {
	home, _ := os.UserHomeDir()
	return &Client{
		SockPath: filepath.Join(home, "Library", "Application Support", "esp32agent", "daemon.sock"),
	}
}

// InfoQuick 350ms 快速探活（用于 status 并发探测，绝不阻塞 8 秒）。
func (c *Client) InfoQuick() map[string]any {
	if _, err := os.Stat(c.SockPath); err != nil {
		return map[string]any{
			"status": "offline",
			"hint":   "esp32agent daemon 未运行（物理蓝牙笔模式按需使用，不影响 L5 极速引擎）",
		}
	}
	res, err := c.rpcSocket(map[string]any{"cmd": "info"}, 100*time.Millisecond)
	if err != nil {
		return map[string]any{
			"status": "offline",
			"error":  err.Error(),
			"hint":   "若需恢复 ESP32 物理蓝牙触控笔，请在 macOS 顶部菜单栏开关一次蓝牙刷新缓存后再测",
		}
	}
	return res
}

// RPC 向 ESP32-S3 发送物理操控指令（tap / swipe / button / keys / text / info）。
func (c *Client) RPC(payload map[string]any, timeout time.Duration) (map[string]any, error) {
	if _, err := os.Stat(c.SockPath); err == nil {
		if res, err := c.rpcSocket(payload, timeout); err == nil {
			return res, nil
		}
	}
	// Socket 不存在或失效时，显式 --esp32 操作才走 CLI 回退
	return c.fallbackCLI(payload)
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
