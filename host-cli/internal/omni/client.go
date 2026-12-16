package omni

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"time"
)

// Client 通过 HTTP/1.1 Keep-Alive REST API 控制运行 esp32-omni 固件的 ESP32-S3 开发板。
type Client struct {
	Host       string
	CacheDir   string
	Transport  *http.Transport
	HTTPClient *http.Client
}

func newDirectTransport() *http.Transport {
	dialer := &net.Dialer{
		Timeout:   4 * time.Second,
		KeepAlive: 30 * time.Second,
	}
	return &http.Transport{
		Proxy:               nil, // 强制局域网直连，避免被 Clash HTTP/SOCKS5 代理劫持
		DialContext:         dialer.DialContext,
		MaxIdleConns:        16,
		MaxIdleConnsPerHost: 8,
		IdleConnTimeout:     60 * time.Second,
		DisableCompression:  true, // 局域网低延迟直传 JSON/PCM/WAV 零压缩开销
	}
}

func newDirectHTTPClient(timeout time.Duration) *http.Client {
	return &http.Client{
		Timeout:   timeout,
		Transport: newDirectTransport(),
	}
}

func (c *Client) doWithTimeout(req *http.Request, timeout time.Duration) (*http.Response, error) {
	ctx, cancel := context.WithTimeout(req.Context(), timeout)
	defer cancel()
	// 复用同一个 Transport 连接池，免去每次重建 TCP 三次握手！
	cli := &http.Client{Transport: c.Transport}
	return cli.Do(req.WithContext(ctx))
}

func (c *Client) getWithTimeout(rawURL string, timeout time.Duration) (*http.Response, error) {
	req, err := http.NewRequest(http.MethodGet, rawURL, nil)
	if err != nil {
		return nil, err
	}
	return c.doWithTimeout(req, timeout)
}

// NewClient 创建 ESP32-Omni 客户端，自动解析已保存的主机地址或 mDNS（esp32-omni.local）。
func NewClient(explicitHost string) *Client {
	home, _ := os.UserHomeDir()
	cacheDir := filepath.Join(home, ".cache", "phone-turbo")
	_ = os.MkdirAll(cacheDir, 0o755)
	tr := newDirectTransport()
	c := &Client{
		CacheDir:  cacheDir,
		Transport: tr,
		HTTPClient: &http.Client{
			Timeout:   12 * time.Second,
			Transport: tr,
		},
	}
	if explicitHost != "" {
		c.Host = normalizeHost(explicitHost)
	} else if env := os.Getenv("ESP32_OMNI_HOST"); env != "" {
		c.Host = normalizeHost(env)
	} else if saved := c.loadSavedHost(); saved != "" {
		c.Host = saved
	} else {
		c.Host = "esp32-omni.local"
	}
	return c
}

func normalizeHost(h string) string {
	h = strings.TrimSpace(h)
	h = strings.TrimPrefix(h, "http://")
	h = strings.TrimPrefix(h, "https://")
	return strings.TrimRight(h, "/")
}

func (c *Client) hostCachePath() string {
	return filepath.Join(c.CacheDir, "omni_host.txt")
}

func (c *Client) loadSavedHost() string {
	b, err := os.ReadFile(c.hostCachePath())
	if err != nil {
		return ""
	}
	return normalizeHost(string(b))
}

// SaveHost 持久化记住 ESP32-Omni 的局域网 IP 或主机名。
func (c *Client) SaveHost(host string) {
	h := normalizeHost(host)
	if h != "" {
		c.Host = h
		_ = os.WriteFile(c.hostCachePath(), []byte(h+"\n"), 0o644)
	}
}

func (c *Client) baseURL() string {
	return "http://" + c.Host
}

func (c *Client) getJSON(path string, params url.Values) (map[string]any, error) {
	return c.getJSONWithTimeout(path, params, 0)
}

func (c *Client) getJSONWithTimeout(path string, params url.Values, timeout time.Duration) (map[string]any, error) {
	u := c.baseURL() + path
	if len(params) > 0 {
		u += "?" + params.Encode()
	}
	var (
		resp *http.Response
		err  error
	)
	if timeout > 0 {
		resp, err = c.getWithTimeout(u, timeout)
	} else {
		resp, err = c.HTTPClient.Get(u)
	}
	if err != nil {
		return nil, fmt.Errorf("连接 ESP32-Omni (%s) 失败: %w", c.Host, err)
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil {
		return nil, err
	}
	var out map[string]any
	if err := json.Unmarshal(body, &out); err != nil {
		return nil, fmt.Errorf("ESP32 响应非 JSON (%d): %s", resp.StatusCode, strings.TrimSpace(string(body)))
	}
	if ok, _ := out["ok"].(bool); !ok && resp.StatusCode >= 400 {
		return out, fmt.Errorf("ESP32 返回错误: %v", out["error"])
	}
	return out, nil
}

// Status 读取芯片、8MB PSRAM、Wi-Fi、I2C、OLED、音频、RGB 灯、外接灯与 BLE HID 全量状态。
func (c *Client) Status() (map[string]any, error) {
	return c.getJSON("/api/status", nil)
}

// SelfTest 一键触发全硬件自检（I2C 扫表 + OLED 测试屏 + RGB 轮闪 + 扬声器旋律 + 麦克风采样 + 外接灯闪烁）。
func (c *Client) SelfTest() (map[string]any, error) {
	return c.getJSON("/api/selftest", nil)
}

// Oled 控制 SSD1306 显示屏（标题、4 行文字、进度条、开关屏、亮度、仪表盘模式、分辨率高度）。
func (c *Client) Oled(params map[string]string) (map[string]any, error) {
	v := url.Values{}
	for k, val := range params {
		if val != "" {
			v.Set(k, val)
		}
	}
	return c.getJSON("/api/oled", v)
}

// Led 控制板载 WS2812 RGB 炫彩灯（solid / breathe / rainbow / blink / vu / off）。
func (c *Client) Led(mode string, r, g, b, brightness, speedMs int) (map[string]any, error) {
	v := url.Values{}
	if mode != "" {
		v.Set("mode", mode)
	}
	if r >= 0 {
		v.Set("r", fmt.Sprintf("%d", r))
	}
	if g >= 0 {
		v.Set("g", fmt.Sprintf("%d", g))
	}
	if b >= 0 {
		v.Set("b", fmt.Sprintf("%d", b))
	}
	if brightness >= 0 {
		v.Set("brightness", fmt.Sprintf("%d", brightness))
	}
	if speedMs >= 100 {
		v.Set("speed_ms", fmt.Sprintf("%d", speedMs))
	}
	return c.getJSON("/api/led", v)
}

// Tone 播放指定频率单音或预设旋律（boot / notify / success / alert / error / click）。
func (c *Client) Tone(preset string, freqHz, durMs int) (map[string]any, error) {
	v := url.Values{}
	if preset != "" {
		v.Set("preset", preset)
	} else {
		if freqHz > 0 {
			v.Set("freq", fmt.Sprintf("%d", freqHz))
		}
		if durMs > 0 {
			v.Set("ms", fmt.Sprintf("%d", durMs))
		}
	}
	return c.getJSON("/api/audio/tone", v)
}

// SetAudio 设置音量（0–100）或热切换 I2S 模式（simplex / duplex）。
func (c *Client) SetAudio(volume int, mode string) (map[string]any, error) {
	v := url.Values{}
	if volume >= 0 {
		v.Set("value", fmt.Sprintf("%d", volume))
	}
	if mode != "" {
		v.Set("mode", mode)
	}
	return c.getJSON("/api/audio/volume", v)
}

// Mic 读取当前麦克风实时 RMS / 分贝 / 归一化电平。
func (c *Client) Mic() (map[string]any, error) {
	return c.getJSON("/api/audio/mic", nil)
}

// RecordWav 调用 ESP32 8MB PSRAM 录制标准 16kHz 16-bit WAV 并保存到本地。
func (c *Client) RecordWav(seconds float64, outPath string) (map[string]any, error) {
	return c.RecordWavAuto(seconds, outPath, false, 900)
}

// RecordWavAuto 支持普通定长录音与动态静音自动停录（autoStop=true）。
func (c *Client) RecordWavAuto(seconds float64, outPath string, autoStop bool, silenceMs int) (map[string]any, error) {
	if seconds <= 0 {
		seconds = 4.0
	}
	if outPath == "" {
		outPath = "/tmp/esp32-omni-rec.wav"
	}
	u := fmt.Sprintf("%s/api/audio/record?sec=%.1f", c.baseURL(), seconds)
	if autoStop {
		if silenceMs <= 0 {
			silenceMs = 900
		}
		u += fmt.Sprintf("&auto_stop=1&silence_ms=%d", silenceMs)
	}
	resp, err := c.getWithTimeout(u, time.Duration(seconds+12)*time.Second)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	data, err := io.ReadAll(resp.Body)
	if err != nil {
		return nil, err
	}
	if resp.StatusCode != 200 || len(data) < 44 || string(data[:4]) != "RIFF" {
		return nil, fmt.Errorf("录音失败 (%d): %s", resp.StatusCode, string(data))
	}
	_ = os.MkdirAll(filepath.Dir(outPath), 0o755)
	if err := os.WriteFile(outPath, data, 0o644); err != nil {
		return nil, err
	}
	actualSec := float64(len(data)-44) / float64(16000*2)
	return map[string]any{
		"ok":         true,
		"path":       outPath,
		"size_kb":    float64(len(data)) / 1024.0,
		"duration_s": actualSec,
		"auto_stop":  autoStop,
	}, nil
}

// DownloadPttWav 拉取 ESP32 按住 TOUCH 键录完的精准时长 PTT WAV。
func (c *Client) DownloadPttWav(outPath string) (map[string]any, error) {
	if outPath == "" {
		outPath = "/tmp/esp32-omni-ptt.wav"
	}
	resp, err := c.getWithTimeout(c.baseURL()+"/api/audio/ptt_wav", 15*time.Second)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	data, err := io.ReadAll(resp.Body)
	if err != nil {
		return nil, err
	}
	if resp.StatusCode != 200 || len(data) < 44 || string(data[:4]) != "RIFF" {
		return nil, fmt.Errorf("拉取 PTT 录音失败 (%d): %s", resp.StatusCode, string(data))
	}
	_ = os.MkdirAll(filepath.Dir(outPath), 0o755)
	if err := os.WriteFile(outPath, data, 0o644); err != nil {
		return nil, err
	}
	actualSec := float64(len(data)-44) / float64(16000*2)
	return map[string]any{
		"ok":         true,
		"path":       outPath,
		"size_kb":    float64(len(data)) / 1024.0,
		"duration_s": actualSec,
	}, nil
}

// Loopback 触发 ESP32 音频环回测试（录音 sec 秒并立刻原声经喇叭回放）。
func (c *Client) Loopback(seconds float64) (map[string]any, error) {
	if seconds <= 0 {
		seconds = 3.0
	}
	u := fmt.Sprintf("%s/api/audio/loopback?sec=%.1f", c.baseURL(), seconds)
	resp, err := c.getWithTimeout(u, time.Duration(seconds*2+10)*time.Second)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil {
		return nil, err
	}
	var out map[string]any
	if err := json.Unmarshal(body, &out); err != nil {
		return nil, fmt.Errorf("环回响应非 JSON (%d): %s", resp.StatusCode, strings.TrimSpace(string(body)))
	}
	return out, nil
}

// Wifi 管理多组 Wi-Fi 记忆、扫描、连接、SoftAP 开关、发射功率与省电模式。
func (c *Client) Wifi(params map[string]string) (map[string]any, error) {
	v := url.Values{}
	for k, val := range params {
		if val != "" {
			v.Set(k, val)
		}
	}
	u := c.baseURL() + "/api/wifi"
	if len(v) > 0 {
		u += "?" + v.Encode()
	}
	resp, err := c.getWithTimeout(u, 25*time.Second)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil {
		return nil, err
	}
	var out map[string]any
	if err := json.Unmarshal(body, &out); err != nil {
		return nil, fmt.Errorf("Wi-Fi 接口响应非 JSON (%d): %s", resp.StatusCode, strings.TrimSpace(string(body)))
	}
	return out, nil
}

// OtaUpload 通过原始二进制流式直传 POST /api/ota 写入 ESP32 另一 OTA 分区并重启（零 multipart 二次拷贝）。
func (c *Client) OtaUpload(binPath string) (map[string]any, error) {
	data, err := os.ReadFile(binPath)
	if err != nil {
		return nil, fmt.Errorf("读取固件文件失败: %w", err)
	}
	if len(data) < 65536 || data[0] != 0xE9 {
		return nil, fmt.Errorf("无效的 ESP32 固件镜像（size=%d, magic=0x%02x）", len(data), data[0])
	}
	req, err := http.NewRequest(http.MethodPost, c.baseURL()+"/api/ota", bytes.NewReader(data))
	if err != nil {
		return nil, err
	}
	req.ContentLength = int64(len(data))
	req.Header.Set("Content-Type", "application/octet-stream")
	resp, err := c.doWithTimeout(req, 90*time.Second)
	if err != nil {
		return nil, fmt.Errorf("无线 OTA 上传失败: %w", err)
	}
	defer resp.Body.Close()
	rb, _ := io.ReadAll(resp.Body)
	var out map[string]any
	if err := json.Unmarshal(rb, &out); err != nil {
		return nil, fmt.Errorf("OTA 响应非 JSON (%d): %s", resp.StatusCode, strings.TrimSpace(string(rb)))
	}
	if ok, _ := out["ok"].(bool); !ok {
		return out, fmt.Errorf("OTA 失败: %v", out["error"])
	}
	return out, nil
}

// Time 读取 ESP32 本地 NTP 精准时间。
func (c *Client) Time() (map[string]any, error) {
	return c.getJSON("/api/time", nil)
}

// Reboot 远程重启 ESP32。
func (c *Client) Reboot() (map[string]any, error) {
	return c.getJSON("/api/reboot", nil)
}

// StopAudio 瞬时硬打断 ESP32 当前异步流式语音播报（<=20 ms 生效）。
func (c *Client) StopAudio() (map[string]any, error) {
	return c.getJSON("/api/audio/stop", nil)
}

// Emotions 读取 ESP32 内置支持的全部动态 Emoji 表情清单。
func (c *Client) Emotions() (map[string]any, error) {
	return c.getJSON("/api/oled/emotions", nil)
}

// splitSentencesForStream 按中英文句末标点切分较长播报文本，实现首句亚秒开声、后续无缝续播。
func splitSentencesForStream(text string) []string {
	text = strings.TrimSpace(text)
	runes := []rune(text)
	if len(runes) <= 22 {
		return []string{text}
	}
	var out []string
	var cur []rune
	for _, r := range runes {
		cur = append(cur, r)
		if (r == '。' || r == '！' || r == '？' || r == '；' || r == '!' || r == '?' || r == '\n') && len(cur) >= 8 {
			s := strings.TrimSpace(string(cur))
			if s != "" {
				out = append(out, s)
			}
			cur = cur[:0]
		}
	}
	if len(cur) > 0 {
		s := strings.TrimSpace(string(cur))
		if s != "" {
			if len([]rune(s)) < 6 && len(out) > 0 {
				out[len(out)-1] += s
			} else {
				out = append(out, s)
			}
		}
	}
	if len(out) == 0 {
		return []string{text}
	}
	return out
}

func (c *Client) synthPCM16(text, voice string) ([]byte, error) {
	tmpDir, err := os.MkdirTemp("", "esp32-tts-*")
	if err != nil {
		return nil, err
	}
	defer os.RemoveAll(tmpDir)

	aiffPath := filepath.Join(tmpDir, "tts.aiff")
	wavPath := filepath.Join(tmpDir, "tts.wav")

	sayArgs := []string{"-o", aiffPath}
	if voice != "" {
		sayArgs = append(sayArgs, "-v", voice)
	}
	sayArgs = append(sayArgs, text)
	if out, err := exec.Command("say", sayArgs...).CombinedOutput(); err != nil {
		return nil, fmt.Errorf("macOS say 合成失败: %v (%s)", err, strings.TrimSpace(string(out)))
	}
	if out, err := exec.Command("afconvert", "-f", "WAVE", "-d", "LEI16@16000", "-c", "1", aiffPath, wavPath).CombinedOutput(); err != nil {
		return nil, fmt.Errorf("afconvert 转码失败: %v (%s)", err, strings.TrimSpace(string(out)))
	}
	wavBytes, err := os.ReadFile(wavPath)
	if err != nil || len(wavBytes) <= 44 {
		return nil, fmt.Errorf("读取转码 WAV 失败: %v", err)
	}
	pcm := extractWavPCM(wavBytes)
	if len(pcm) < 2 {
		return nil, errors.New("WAV 中未找到有效 PCM 数据块")
	}
	return pcm, nil
}

// Speak 在 macOS 本地按句并发预合成 16kHz PCM + 原始二进制直传 /api/audio/raw_pcm（复用 Keep-Alive 连接，首句即发声，中途被打断立即止损）。
func (c *Client) Speak(text, voice string) (map[string]any, error) {
	if strings.TrimSpace(text) == "" {
		return nil, errors.New("播报文本不能为空")
	}
	sentences := splitSentencesForStream(text)
	type synthItem struct {
		pcm []byte
		err error
	}
	// 生产者-消费者流水线：推送第 i 句的同时，后台 goroutine 并行合成第 i+1 句！
	ch := make(chan synthItem, 2)
	stopCh := make(chan struct{})
	go func() {
		defer close(ch)
		for _, seg := range sentences {
			select {
			case <-stopCh:
				return
			default:
			}
			pcm, err := c.synthPCM16(seg, voice)
			select {
			case ch <- synthItem{pcm: pcm, err: err}:
			case <-stopCh:
				return
			}
			if err != nil {
				return
			}
		}
	}()
	defer close(stopCh)

	totalSent := 0
	totalPlayed := 0
	aborted := false
	streamGen := 0

	idx := 0
	for item := range ch {
		if item.err != nil {
			return nil, item.err
		}
		pcm := item.pcm
		endpoint := c.baseURL() + "/api/audio/raw_pcm"
		if idx > 0 {
			endpoint += fmt.Sprintf("?append=1&gen=%d", streamGen)
		}
		req, err := http.NewRequest(http.MethodPost, endpoint, bytes.NewReader(pcm))
		if err != nil {
			return nil, err
		}
		req.ContentLength = int64(len(pcm))
		req.Header.Set("Content-Type", "application/octet-stream")
		resp, err := c.doWithTimeout(req, 35*time.Second)
		if err != nil {
			return nil, fmt.Errorf("推送语音至 ESP32 失败: %w", err)
		}
		rb, _ := io.ReadAll(resp.Body)
		_ = resp.Body.Close()
		var jr map[string]any
		if json.Unmarshal(rb, &jr) == nil {
			if bp, ok := jr["bytes_played"].(float64); ok {
				totalPlayed += int(bp)
			}
			if sg, ok := jr["stream_gen"].(float64); ok && idx == 0 {
				streamGen = int(sg)
			}
			if ab, ok := jr["aborted"].(bool); ok && ab {
				aborted = true
			}
		}
		totalSent += len(pcm)
		idx++
		if aborted {
			break
		}
	}
	if totalPlayed == 0 && !aborted {
		return nil, fmt.Errorf("ESP32 报告 bytes_played=0（已发送 %d 字节）", totalSent)
	}
	return map[string]any{
		"ok":           true,
		"text":         text,
		"segments":     len(sentences),
		"pcm_bytes":    totalSent,
		"bytes_played": totalPlayed,
		"aborted":      aborted,
		"duration_s":   float64(totalPlayed) / float64(16000*2),
	}, nil
}

// Lamp 控制 GPIO18 外接灯开关与 PWM 亮度（0..255）。
func (c *Client) Lamp(on bool, duty int) (map[string]any, error) {
	v := url.Values{}
	if on {
		v.Set("on", "1")
	} else {
		v.Set("on", "0")
	}
	if duty >= 0 {
		v.Set("duty", fmt.Sprintf("%d", duty))
	}
	return c.getJSON("/api/lamp", v)
}

// Events 读取物理按键事件队列（支持 clear=true 读取后清空）。
func (c *Client) Events(clear bool) (map[string]any, error) {
	v := url.Values{}
	if clear {
		v.Set("clear", "1")
	}
	return c.getJSON("/api/events", v)
}

// Hid 通过 ESP32 BLE HID 向已配对手机/电脑发送物理按键、文本或绝对坐标点击。
func (c *Client) Hid(params map[string]string) (map[string]any, error) {
	return c.hidWithTimeout(params, 0)
}

// HidTimeout 与 Hid 相同但带请求级超时（用于快速探活与受限的物理控制通道）。
func (c *Client) HidTimeout(params map[string]string, timeout time.Duration) (map[string]any, error) {
	return c.hidWithTimeout(params, timeout)
}

func (c *Client) hidWithTimeout(params map[string]string, timeout time.Duration) (map[string]any, error) {
	v := url.Values{}
	for k, val := range params {
		if val != "" {
			v.Set(k, val)
		}
	}
	return c.getJSONWithTimeout("/api/hid", v, timeout)
}

// ProbeHost 检查某 IP/主机是否运行 esp32-omni HTTP 服务。
func ProbeHost(host string, timeout time.Duration) bool {
	conn, err := net.DialTimeout("tcp", net.JoinHostPort(host, "80"), timeout)
	if err != nil {
		return false
	}
	_ = conn.Close()
	cli := newDirectHTTPClient(timeout + 400*time.Millisecond)
	resp, err := cli.Get("http://" + host + "/api/status")
	if err != nil {
		return false
	}
	defer resp.Body.Close()
	b, _ := io.ReadAll(io.LimitReader(resp.Body, 512))
	return strings.Contains(string(b), "-omni") || strings.Contains(string(b), `"ble_hid"`)
}

// extractWavPCM 精准定位标准 WAV 文件中的 "data" chunk（跳过 FLLR 等附加 chunk）。
func extractWavPCM(wav []byte) []byte {
	if len(wav) < 44 || string(wav[:4]) != "RIFF" {
		return nil
	}
	pos := 12
	for pos+8 <= len(wav) {
		id := string(wav[pos : pos+4])
		sz := int(wav[pos+4]) | int(wav[pos+5])<<8 | int(wav[pos+6])<<16 | int(wav[pos+7])<<24
		pos += 8
		if id == "data" {
			end := pos + sz
			if end > len(wav) {
				end = len(wav)
			}
			return wav[pos:end]
		}
		if sz < 0 {
			break
		}
		pos += sz
		if sz%2 == 1 {
			pos++
		}
	}
	return wav[44:]
}
