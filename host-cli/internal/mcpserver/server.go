package mcpserver

import (
	"bufio"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"

	"phone-turbo/internal/adb"
	"phone-turbo/internal/device"
	"phone-turbo/internal/esp32"
	"phone-turbo/internal/macro"
	"phone-turbo/internal/omni"
)

// Server 实现标准 MCP（Model Context Protocol）JSON-RPC 2.0 over stdio 服务端。
// 常驻进程复用手机端 L5 PhoneTurboServer 长连接，实现零启动开销的毫秒级工具调用。
type Server struct {
	Version string
	ADB     *adb.Client
	Dev     *device.Client
	ESP     *esp32.Client
	Serial  string

	omniMu     sync.Mutex
	omniPool   map[string]*omni.Client // 复用 Keep-Alive HTTP 连接池，彻底消除每次工具调用重建 TCP
	lastInfoMu sync.Mutex
	lastInfo   *device.InfoResp
	lastInfoAt time.Time
}

func (s *Server) omniClient(host string) *omni.Client {
	s.omniMu.Lock()
	defer s.omniMu.Unlock()
	if s.omniPool == nil {
		s.omniPool = make(map[string]*omni.Client)
	}
	key := strings.TrimSpace(host)
	if oc, ok := s.omniPool[key]; ok {
		return oc
	}
	oc := omni.NewClient(key)
	s.omniPool[key] = oc
	return oc
}

type rpcMsg struct {
	JSONRPC string          `json:"jsonrpc"`
	ID      json.RawMessage `json:"id,omitempty"`
	Method  string          `json:"method,omitempty"`
	Params  json.RawMessage `json:"params,omitempty"`
	Result  json.RawMessage `json:"result,omitempty"`
	Error   *rpcError       `json:"error,omitempty"`
}

type rpcError struct {
	Code    int    `json:"code"`
	Message string `json:"message"`
}

type toolDef struct {
	Name        string         `json:"name"`
	Description string         `json:"description"`
	InputSchema map[string]any `json:"inputSchema"`
}

// New 创建 MCP Server 实例。
func New(version string, adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client, serial string) *Server {
	return &Server{
		Version: version,
		ADB:     adbCli,
		Dev:     devCli,
		ESP:     espCli,
		Serial:  serial,
	}
}

// ServeStdio 启动标准 stdio JSON-RPC 2.0 循环（每行一条消息，绝不向 stdout 输出日志）。
func (s *Server) ServeStdio(in io.Reader, out io.Writer) error {
	r := bufio.NewReaderSize(in, 4<<20)
	enc := json.NewEncoder(out)
	enc.SetEscapeHTML(false)

	for {
		line, err := r.ReadBytes('\n')
		trimmed := strings.TrimSpace(string(line))
		if trimmed != "" {
			var req rpcMsg
			if uerr := json.Unmarshal([]byte(trimmed), &req); uerr != nil {
				_ = enc.Encode(rpcMsg{
					JSONRPC: "2.0",
					ID:      json.RawMessage("null"),
					Error:   &rpcError{Code: -32700, Message: "parse error: " + uerr.Error()},
				})
			} else if resp := s.HandleRPC(req); resp != nil {
				_ = enc.Encode(resp)
			}
		}
		if err != nil {
			if err == io.EOF {
				return nil
			}
			return err
		}
	}
}

// HandleRPC 处理单条 JSON-RPC 请求；若为无 ID 通知消息则返回 nil。
func (s *Server) HandleRPC(req rpcMsg) *rpcMsg {
	// JSON-RPC Notification（无 id 或 id 为空）不得返回响应
	if len(req.ID) == 0 {
		return nil
	}
	resp := &rpcMsg{JSONRPC: "2.0", ID: req.ID}

	switch req.Method {
	case "initialize":
		var p struct {
			ProtocolVersion string `json:"protocolVersion"`
		}
		_ = json.Unmarshal(req.Params, &p)
		proto := p.ProtocolVersion
		if proto == "" {
			proto = "2025-06-18"
		}
		resp.Result = marshalRaw(map[string]any{
			"protocolVersion": proto,
			"capabilities": map[string]any{
				"tools": map[string]any{},
			},
			"serverInfo": map[string]string{
				"name":    "phone-turbo",
				"version": s.Version,
			},
			"instructions": "L5 high-speed Android controller backed by on-device persistent PhoneTurboServer (UiAutomation + InputManagerGlobal) with optional ESP32-S3 hardware stylus fallback. Prefer phone_macro / phone_ui / phone_find / phone_wait_text over repeated screenshots for 10x-100x speed. Never bypass lock screens, app locks, payment keyboards, or system privacy shields; always confirm with the user before sending messages or irreversible actions.",
		})

	case "ping":
		resp.Result = marshalRaw(map[string]any{})

	case "tools/list":
		resp.Result = marshalRaw(map[string]any{
			"tools": ToolDefinitions(),
		})

	case "tools/call":
		var p struct {
			Name      string         `json:"name"`
			Arguments map[string]any `json:"arguments"`
		}
		if err := json.Unmarshal(req.Params, &p); err != nil {
			resp.Error = &rpcError{Code: -32602, Message: "invalid params: " + err.Error()}
			return resp
		}
		if p.Arguments == nil {
			p.Arguments = map[string]any{}
		}
		resp.Result = marshalRaw(s.callTool(p.Name, p.Arguments))

	default:
		resp.Error = &rpcError{Code: -32601, Message: "method not found: " + req.Method}
	}
	return resp
}

// ToolDefinitions 返回全部 15 个 L5 MCP 工具定义与严格 JSON Schema。
func ToolDefinitions() []toolDef {
	engineProp := map[string]any{
		"type":        "string",
		"enum":        []string{"daemon", "adb", "esp32"},
		"description": "Execution engine: daemon (default, L5 persistent kernel ~10ms), adb (standard ADB), esp32 (ESP32-S3 physical Bluetooth stylus).",
	}
	return []toolDef{
		{
			Name:        "phone_status",
			Description: "Concurrently inspect online Android ADB devices, L5 on-device daemon status, and ESP32-S3 Bluetooth channel (~100ms).",
			InputSchema: objSchema(nil, map[string]any{}),
		},
		{
			Name:        "phone_reconnect",
			Description: "Auto-scan the current Wi-Fi /24 subnet on port 5555 in <1s, reconnect wireless ADB, and warm up the L5 on-device kernel.",
			InputSchema: objSchema(nil, map[string]any{}),
		},
		{
			Name:        "phone_info",
			Description: "Read live device screen width/height, awake/screen-on state, foreground package name, and L5 kernel uptime (~10ms).",
			InputSchema: objSchema(nil, map[string]any{}),
		},
		{
			Name:        "phone_open_app",
			Description: "Launch an Android app directly via cached launcher Activity (~70ms). Supports 45+ Chinese/English aliases (e.g., 微信, qq邮箱, 抖音, Soul, 天气) or package name.",
			InputSchema: objSchema([]string{"app"}, map[string]any{
				"app":  map[string]any{"type": "string", "description": "App alias, Chinese name, or package name."},
				"wait": map[string]any{"type": "boolean", "description": "Wait for activity launch completion (default true; set false for ~25ms async launch)."},
			}),
		},
		{
			Name:        "phone_ui",
			Description: "Dump visible UI nodes with center pixel coordinates via persistent UiAutomation (zero waitForIdle; works even on 60fps Douyin video pages).",
			InputSchema: objSchema(nil, map[string]any{
				"filter":      map[string]any{"type": "string", "description": "Optional case-insensitive substring filter on text/content-desc."},
				"all_windows": map[string]any{"type": "boolean", "description": "Include system/overlay windows (default false)."},
				"as_json":     map[string]any{"type": "boolean", "description": "Return structured JSON instead of compact text lines (default false)."},
			}),
		},
		{
			Name:        "phone_find",
			Description: "Ultra-fast (~10ms) native findAccessibilityNodeInfosByText lookup returning matching UI nodes and center pixel coordinates.",
			InputSchema: objSchema([]string{"keyword"}, map[string]any{
				"keyword": map[string]any{"type": "string", "description": "Text or content-desc substring to locate."},
			}),
		},
		{
			Name:        "phone_tap",
			Description: "Tap at native screen pixel coordinates (x, y).",
			InputSchema: objSchema([]string{"x", "y"}, map[string]any{
				"x":      map[string]any{"type": "integer", "description": "X coordinate in native screen pixels."},
				"y":      map[string]any{"type": "integer", "description": "Y coordinate in native screen pixels."},
				"engine": engineProp,
			}),
		},
		{
			Name:        "phone_tap_text",
			Description: "Locate a UI control by keyword (~10ms) and tap its center. Set optional=true to silently skip if not present (e.g. splash ads).",
			InputSchema: objSchema([]string{"keyword"}, map[string]any{
				"keyword":  map[string]any{"type": "string", "description": "Keyword to match control text or content-desc."},
				"index":    map[string]any{"type": "integer", "description": "0-based match index if multiple controls match (default 0)."},
				"optional": map[string]any{"type": "boolean", "description": "If true, return skipped=true instead of error when not found."},
				"engine":   engineProp,
			}),
		},
		{
			Name:        "phone_wait_text",
			Description: "Poll on-device every 35ms until a UI control matching keyword appears; optionally tap it immediately upon appearance.",
			InputSchema: objSchema([]string{"keyword"}, map[string]any{
				"keyword":     map[string]any{"type": "string", "description": "Keyword to wait for."},
				"timeout_sec": map[string]any{"type": "number", "description": "Maximum wait duration in seconds (default 5.0)."},
				"tap":         map[string]any{"type": "boolean", "description": "Tap the matched control as soon as it appears (default false)."},
				"index":       map[string]any{"type": "integer", "description": "0-based match index (default 0)."},
			}),
		},
		{
			Name:        "phone_wait_gone",
			Description: "Poll on-device until a UI control (e.g. loading spinner or splash ad) disappears.",
			InputSchema: objSchema([]string{"keyword"}, map[string]any{
				"keyword":     map[string]any{"type": "string", "description": "Keyword to wait to disappear."},
				"timeout_sec": map[string]any{"type": "number", "description": "Maximum wait duration in seconds (default 5.0)."},
			}),
		},
		{
			Name:        "phone_swipe",
			Description: "Swipe smoothly from (x1, y1) to (x2, y2) with natural ease-out interpolation.",
			InputSchema: objSchema([]string{"x1", "y1", "x2", "y2"}, map[string]any{
				"x1":          map[string]any{"type": "integer"},
				"y1":          map[string]any{"type": "integer"},
				"x2":          map[string]any{"type": "integer"},
				"y2":          map[string]any{"type": "integer"},
				"duration_ms": map[string]any{"type": "integer", "description": "Swipe duration in milliseconds (default 180)."},
				"engine":      engineProp,
			}),
		},
		{
			Name:        "phone_key",
			Description: "Send a navigation or system key: home, back, enter, wake, recent, vol_up, vol_down, del.",
			InputSchema: objSchema([]string{"key"}, map[string]any{
				"key":    map[string]any{"type": "string", "description": "Key name or Android KEYCODE_*."},
				"engine": engineProp,
			}),
		},
		{
			Name:        "phone_type_text",
			Description: "Input ASCII or Chinese/Unicode text into the currently focused field via KeyCharacterMap, Accessibility ACTION_SET_TEXT, or clipboard paste.",
			InputSchema: objSchema([]string{"text"}, map[string]any{
				"text": map[string]any{"type": "string", "description": "Text to enter."},
			}),
		},
		{
			Name:        "phone_screenshot",
			Description: "Capture the phone screen via on-device GPU screenshot and return compressed JPEG. Defaults to 1:1 native resolution (max_size=0, quality=68) so tap coordinates match image pixels with zero scaling error.",
			InputSchema: objSchema(nil, map[string]any{
				"max_size":  map[string]any{"type": "integer", "description": "Max longest edge in pixels; 0 keeps 1:1 native resolution (default 0)."},
				"quality":   map[string]any{"type": "integer", "description": "JPEG quality 10-100 (default 68)."},
				"save_path": map[string]any{"type": "string", "description": "Optional local file path to also save the JPEG."},
			}),
		},
		{
			Name:        "phone_macro",
			Description: "Execute a semicolon-separated batch macro over one persistent connection (supports open, open-wait, wait, wait-text, wait-tap, wait-gone, tap, tap-text, tap-text-if, swipe, key, home, back, enter, wake, text, ui, find, info, shot). Eliminates multi-turn latency.",
			InputSchema: objSchema([]string{"script"}, map[string]any{
				"script": map[string]any{"type": "string", "description": `Semicolon-separated macro, e.g. "open qq邮箱; wait-text 收件箱 3; tap-text-if 跳过; ui".`},
				"engine": engineProp,
			}),
		},
		// ======== ESP32-Omni 全硬件工作台工具 ========
		{
			Name:        "esp32_omni_status",
			Description: "Inspect ESP32-S3 Omni board status: 16MB Flash, 8MB PSRAM, Wi-Fi IP/RSSI, I2C devices, OLED, I2S audio, RGB LED, GPIO18 lamp, BLE HID, and button events.",
			InputSchema: objSchema(nil, map[string]any{
				"host": map[string]any{"type": "string", "description": "Optional ESP32 IP or hostname (defaults to saved host or esp32-omni.local)."},
			}),
		},
		{
			Name:        "esp32_omni_oled",
			Description: "Control ESP32-S3 SSD1306 OLED screen: display title + up to 4 lines + optional progress bar, toggle dashboard mode, power, contrast, invert, or height (64/32).",
			InputSchema: objSchema(nil, map[string]any{
				"host":      map[string]any{"type": "string"},
				"emotion":   map[string]any{"type": "string", "description": "Optional animated pixel emoji (happy, thinking, listening, speaking, cool, sad, etc.)."},
				"title":     map[string]any{"type": "string", "description": "Inverted header bar text."},
				"l1":        map[string]any{"type": "string", "description": "Line 1 text (ASCII)."},
				"l2":        map[string]any{"type": "string"},
				"l3":        map[string]any{"type": "string"},
				"l4":        map[string]any{"type": "string"},
				"progress":  map[string]any{"type": "integer", "description": "Optional progress bar 0-100."},
				"dashboard": map[string]any{"type": "boolean", "description": "Switch back to auto status dashboard."},
				"power":     map[string]any{"type": "boolean", "description": "Turn OLED panel on/off."},
				"contrast":  map[string]any{"type": "integer", "description": "Panel contrast 0-255."},
				"height":    map[string]any{"type": "integer", "description": "OLED panel height: 64 or 32."},
			}),
		},
		{
			Name:        "esp32_omni_led",
			Description: "Control onboard WS2812 RGB LED (GPIO48): solid, breathe, rainbow, blink, vu (mic sound-reactive), or off.",
			InputSchema: objSchema([]string{"mode"}, map[string]any{
				"host":       map[string]any{"type": "string"},
				"mode":       map[string]any{"type": "string", "enum": []string{"solid", "breathe", "rainbow", "blink", "vu", "off"}},
				"r":          map[string]any{"type": "integer", "description": "Red 0-255."},
				"g":          map[string]any{"type": "integer", "description": "Green 0-255."},
				"b":          map[string]any{"type": "integer", "description": "Blue 0-255."},
				"brightness": map[string]any{"type": "integer", "description": "Brightness 0-255."},
				"speed_ms":   map[string]any{"type": "integer", "description": "Animation cycle period in ms."},
			}),
		},
		{
			Name:        "esp32_omni_speak",
			Description: "Synthesize Chinese or English speech locally on macOS and stream 16kHz PCM directly to the ESP32-S3 speaker.",
			InputSchema: objSchema([]string{"text"}, map[string]any{
				"host":  map[string]any{"type": "string"},
				"text":  map[string]any{"type": "string", "description": "Chinese or English text to speak through ESP32 speaker."},
				"voice": map[string]any{"type": "string", "description": "Optional macOS say voice name (e.g. Tingting)."},
			}),
		},
		{
			Name:        "esp32_omni_audio",
			Description: "Play preset melodies (boot/notify/success/alert/error/click) or tone, adjust speaker volume (0-100), switch I2S simplex/duplex, or sample live microphone dB.",
			InputSchema: objSchema(nil, map[string]any{
				"host":    map[string]any{"type": "string"},
				"preset":  map[string]any{"type": "string", "enum": []string{"boot", "notify", "success", "alert", "error", "click"}},
				"freq_hz": map[string]any{"type": "integer"},
				"ms":      map[string]any{"type": "integer"},
				"volume":  map[string]any{"type": "integer", "description": "Set speaker volume 0-100."},
				"mode":    map[string]any{"type": "string", "enum": []string{"simplex", "duplex"}},
				"mic":     map[string]any{"type": "boolean", "description": "If true, sample live microphone RMS/dB."},
			}),
		},
		{
			Name:        "esp32_omni_record",
			Description: "Record 16kHz 16-bit mono WAV audio using ESP32-S3 INMP441 mic and 8MB OPI PSRAM, saving to local path.",
			InputSchema: objSchema(nil, map[string]any{
				"host":     map[string]any{"type": "string"},
				"seconds":  map[string]any{"type": "number", "description": "Recording duration in seconds (0.5-20, default 3)."},
				"out_path": map[string]any{"type": "string", "description": "Local WAV output path (default /tmp/esp32-omni-rec.wav)."},
			}),
		},
		{
			Name:        "esp32_omni_lamp",
			Description: "Control external GPIO18 lamp/relay on/off and PWM duty (0-255).",
			InputSchema: objSchema([]string{"on"}, map[string]any{
				"host": map[string]any{"type": "string"},
				"on":   map[string]any{"type": "boolean"},
				"duty": map[string]any{"type": "integer", "description": "PWM duty 1-255 when on (default 255)."},
			}),
		},
		{
			Name:        "esp32_omni_selftest",
			Description: "Run one-click full hardware self-test on ESP32-S3 (I2C scan, OLED pattern, RGB R->G->B flash, speaker melody, mic sample, lamp blink).",
			InputSchema: objSchema(nil, map[string]any{
				"host": map[string]any{"type": "string"},
			}),
		},
	}
}

func (s *Server) callTool(name string, args map[string]any) map[string]any {
	strArg := func(k, def string) string {
		if v, ok := args[k].(string); ok && v != "" {
			return v
		}
		return def
	}
	intArg := func(k string, def int) int {
		if v, ok := args[k].(float64); ok {
			return int(v)
		}
		return def
	}
	floatArg := func(k string, def float64) float64 {
		if v, ok := args[k].(float64); ok {
			return v
		}
		return def
	}
	boolArg := func(k string, def bool) bool {
		if v, ok := args[k].(bool); ok {
			return v
		}
		return def
	}

	engine := strArg("engine", "daemon")

	switch name {
	case "phone_status":
		t0 := time.Now()
		var (
			wg        sync.WaitGroup
			allDevs   []adb.Device
			realDevs  []adb.Device
			devErr    error
			l5Status  any
			espStatus map[string]any
		)
		wg.Add(3)
		go func() {
			defer wg.Done()
			allDevs, devErr = s.ADB.Devices()
			for _, d := range allDevs {
				if d.State == "device" && !d.IsEmulator {
					realDevs = append(realDevs, d)
				}
			}
		}()
		go func() {
			defer wg.Done()
			// 单次 INFO 直达替代 PING + INFO 双往返，砍半 L5 延迟
			if full, err := s.Dev.Info(); err == nil {
				s.lastInfoMu.Lock()
				s.lastInfo = full
				s.lastInfoAt = time.Now()
				s.lastInfoMu.Unlock()
				l5Status = full
				return
			}
			l5Status = map[string]any{"ok": false, "status": "standby"}
		}()
		go func() {
			defer wg.Done()
			espStatus = s.ESP.InfoQuick()
		}()
		wg.Wait()
		out := map[string]any{
			"version":          s.Version,
			"elapsed_ms":       time.Since(t0).Milliseconds(),
			"adb_real_devices": realDevs,
			"l5_daemon":        l5Status,
			"esp32":            espStatus,
		}
		if devErr != nil {
			out["adb_error"] = devErr.Error()
		}
		return jsonTextResult(out, false)

	case "phone_reconnect":
		res, err := s.ADB.Reconnect()
		if err != nil {
			return textResult(err.Error(), true)
		}
		l5Ready := false
		if res.OK && len(res.RealDevices) > 0 {
			if err := s.Dev.EnsureReady(false); err == nil {
				l5Ready = true
			}
		}
		return jsonTextResult(map[string]any{
			"ok":           res.OK,
			"subnet":       res.Subnet,
			"local_ip":     res.LocalIP,
			"fast_path":    res.FastPath,
			"real_devices": res.RealDevices,
			"l5_ready":     l5Ready,
			"elapsed_ms":   res.ElapsedMs,
		}, !res.OK)

	case "phone_info":
		info, err := s.Dev.Info()
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(info, false)

	case "phone_open_app":
		appName := strArg("app", "")
		if appName == "" {
			return textResult("missing required argument: app", true)
		}
		serial, err := s.ADB.PickSerial(s.Serial)
		if err != nil {
			return textResult(err.Error(), true)
		}
		res, err := s.ADB.OpenApp(serial, appName, boolArg("wait", true))
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "phone_ui":
		t0 := time.Now()
		resp, err := s.Dev.UI(false, boolArg("all_windows", false))
		if err != nil {
			return textResult(err.Error(), true)
		}
		filter := strings.ToLower(strArg("filter", ""))
		nodes := resp.Nodes
		if filter != "" {
			filtered := make([]device.Node, 0, len(nodes))
			for _, n := range nodes {
				if strings.Contains(strings.ToLower(n.Text+" "+n.Desc), filter) {
					filtered = append(filtered, n)
				}
			}
			nodes = filtered
		}
		if boolArg("as_json", false) {
			return jsonTextResult(map[string]any{
				"dump_ms":  resp.ElapsedMs,
				"total_ms": time.Since(t0).Milliseconds(),
				"count":    len(nodes),
				"nodes":    nodes,
			}, false)
		}
		var sb strings.Builder
		fmt.Fprintf(&sb, "# UI dump %dms (total %dms) | %d nodes (*=clickable)\n",
			resp.ElapsedMs, time.Since(t0).Milliseconds(), len(nodes))
		for _, n := range nodes {
			if n.Label != "" {
				star := " "
				if n.Clickable {
					star = "*"
				}
				fmt.Fprintf(&sb, "(%4d,%4d) %s %s\n", n.X, n.Y, star, n.Label)
			}
		}
		return textResult(strings.TrimRight(sb.String(), "\n"), false)

	case "phone_find":
		kw := strArg("keyword", "")
		if kw == "" {
			return textResult("missing required argument: keyword", true)
		}
		t0 := time.Now()
		resp, err := s.Dev.Find(kw)
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(map[string]any{
			"ok":        true,
			"device_ms": resp.ElapsedMs,
			"total_ms":  time.Since(t0).Milliseconds(),
			"count":     resp.Count,
			"nodes":     resp.Nodes,
		}, false)

	case "phone_tap":
		x := intArg("x", -1)
		y := intArg("y", -1)
		if x < 0 || y < 0 {
			return textResult("missing valid integer coordinates x, y", true)
		}
		r := s.newRunner(engine)
		steps, err := r.Run(fmt.Sprintf("tap %d %d", x, y))
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(steps[0], false)

	case "phone_tap_text":
		kw := strArg("keyword", "")
		if kw == "" {
			return textResult("missing required argument: keyword", true)
		}
		idx := intArg("index", 0)
		opt := boolArg("optional", false)
		if engine == "esp32" {
			act := "tap-text"
			if opt {
				act = "tap-text-if"
			}
			r := s.newRunner("esp32")
			steps, err := r.Run(fmt.Sprintf("%s %q %d", act, kw, idx))
			if err != nil {
				return textResult(err.Error(), true)
			}
			return jsonTextResult(steps[0], false)
		}
		res, err := s.Dev.TapText(kw, idx, opt)
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "phone_wait_text":
		kw := strArg("keyword", "")
		if kw == "" {
			return textResult("missing required argument: keyword", true)
		}
		timeoutSec := floatArg("timeout_sec", 5.0)
		res, err := s.Dev.WaitText(kw, int(timeoutSec*1000), boolArg("tap", false), intArg("index", 0))
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "phone_wait_gone":
		kw := strArg("keyword", "")
		if kw == "" {
			return textResult("missing required argument: keyword", true)
		}
		timeoutSec := floatArg("timeout_sec", 5.0)
		res, err := s.Dev.WaitGone(kw, int(timeoutSec*1000))
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "phone_swipe":
		x1, y1 := intArg("x1", -1), intArg("y1", -1)
		x2, y2 := intArg("x2", -1), intArg("y2", -1)
		if x1 < 0 || y1 < 0 || x2 < 0 || y2 < 0 {
			return textResult("missing valid integer coordinates x1, y1, x2, y2", true)
		}
		dur := intArg("duration_ms", 180)
		r := s.newRunner(engine)
		steps, err := r.Run(fmt.Sprintf("swipe %d %d %d %d %d", x1, y1, x2, y2, dur))
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(steps[0], false)

	case "phone_key":
		k := strArg("key", "")
		if k == "" {
			return textResult("missing required argument: key", true)
		}
		r := s.newRunner(engine)
		steps, err := r.Run("key " + k)
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(steps[0], false)

	case "phone_type_text":
		content := strArg("text", "")
		res, err := s.Dev.Text(content)
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "phone_screenshot":
		t0 := time.Now()
		// 默认 max_size=0 保持 1:1 原生分辨率 JPEG 68%，保证视觉坐标零偏移
		maxSize := intArg("max_size", 0)
		quality := intArg("quality", 68)
		savePath := strArg("save_path", "")

		jpg, err := s.Dev.Shot(maxSize, quality)
		if err != nil {
			return textResult(err.Error(), true)
		}
		if savePath != "" {
			_ = os.MkdirAll(filepath.Dir(savePath), 0o755)
			_ = os.WriteFile(savePath, jpg, 0o644)
		}
		meta := fmt.Sprintf("JPEG %.1fKB (%dms)", float64(len(jpg))/1024.0, time.Since(t0).Milliseconds())
		// 优先使用 5 秒内热缓存设备尺寸/状态，免去截屏后二次串行往返
		var info *device.InfoResp
		s.lastInfoMu.Lock()
		if s.lastInfo != nil && time.Since(s.lastInfoAt) < 5*time.Second {
			info = s.lastInfo
		}
		s.lastInfoMu.Unlock()
		if info == nil {
			if fresh, err := s.Dev.Info(); err == nil {
				info = fresh
				s.lastInfoMu.Lock()
				s.lastInfo = fresh
				s.lastInfoAt = time.Now()
				s.lastInfoMu.Unlock()
			}
		}
		if info != nil {
			if maxSize == 0 {
				meta = fmt.Sprintf("%dx%d native 1:1 screenshot (%s); tap coordinates match image pixels directly. foreground=%s awake=%v",
					info.Width, info.Height, meta, info.Package, info.Awake)
			} else {
				meta = fmt.Sprintf("screen=%dx%d scaled max_size=%d (%s); phone_tap always uses native screen pixels (%dx%d). foreground=%s awake=%v",
					info.Width, info.Height, maxSize, meta, info.Width, info.Height, info.Package, info.Awake)
			}
		}
		return map[string]any{
			"content": []map[string]any{
				{
					"type":     "image",
					"data":     base64.StdEncoding.EncodeToString(jpg),
					"mimeType": "image/jpeg",
				},
				{
					"type": "text",
					"text": meta,
				},
			},
			"isError": false,
		}

	case "phone_macro":
		script := strArg("script", "")
		if script == "" {
			return textResult("missing required argument: script", true)
		}
		t0 := time.Now()
		r := s.newRunner(engine)
		steps, err := r.Run(script)
		if err != nil {
			return jsonTextResult(map[string]any{
				"ok":       false,
				"error":    err.Error(),
				"total_ms": time.Since(t0).Milliseconds(),
				"steps":    steps,
			}, true)
		}
		return jsonTextResult(map[string]any{
			"ok":       true,
			"total_ms": time.Since(t0).Milliseconds(),
			"steps":    steps,
		}, false)

	case "esp32_omni_status":
		oc := s.omniClient(strArg("host", ""))
		if h := strArg("host", ""); h != "" {
			oc.SaveHost(h)
		}
		res, err := oc.Status()
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "esp32_omni_oled":
		oc := s.omniClient(strArg("host", ""))
		params := map[string]string{}
		for _, k := range []string{"emotion", "title", "l1", "l2", "l3", "l4"} {
			if v := strArg(k, ""); v != "" {
				params[k] = v
			}
		}
		if _, has := args["progress"]; has {
			params["progress"] = fmt.Sprintf("%d", intArg("progress", -1))
		}
		if _, has := args["dashboard"]; has {
			if boolArg("dashboard", true) {
				params["dashboard"] = "1"
			} else {
				params["dashboard"] = "0"
			}
		}
		if _, has := args["power"]; has {
			if boolArg("power", true) {
				params["power"] = "1"
			} else {
				params["power"] = "0"
			}
		}
		if _, has := args["contrast"]; has {
			params["contrast"] = fmt.Sprintf("%d", intArg("contrast", 200))
		}
		if _, has := args["height"]; has {
			params["height"] = fmt.Sprintf("%d", intArg("height", 64))
		}
		res, err := oc.Oled(params)
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "esp32_omni_led":
		oc := s.omniClient(strArg("host", ""))
		rVal, gVal, bVal, bri, spd := -1, -1, -1, -1, -1
		if _, ok := args["r"]; ok {
			rVal = intArg("r", 0)
		}
		if _, ok := args["g"]; ok {
			gVal = intArg("g", 0)
		}
		if _, ok := args["b"]; ok {
			bVal = intArg("b", 0)
		}
		if _, ok := args["brightness"]; ok {
			bri = intArg("brightness", 36)
		}
		if _, ok := args["speed_ms"]; ok {
			spd = intArg("speed_ms", 1500)
		}
		res, err := oc.Led(strArg("mode", "breathe"), rVal, gVal, bVal, bri, spd)
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "esp32_omni_speak":
		oc := s.omniClient(strArg("host", ""))
		res, err := oc.Speak(strArg("text", ""), strArg("voice", ""))
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "esp32_omni_audio":
		oc := s.omniClient(strArg("host", ""))
		if boolArg("mic", false) {
			res, err := oc.Mic()
			if err != nil {
				return textResult(err.Error(), true)
			}
			return jsonTextResult(res, false)
		}
		if _, hasVol := args["volume"]; hasVol || strArg("mode", "") != "" {
			vol := -1
			if hasVol {
				vol = intArg("volume", 65)
			}
			res, err := oc.SetAudio(vol, strArg("mode", ""))
			if err != nil {
				return textResult(err.Error(), true)
			}
			if strArg("preset", "") == "" && intArg("freq_hz", 0) <= 0 {
				return jsonTextResult(res, false)
			}
		}
		res, err := oc.Tone(strArg("preset", ""), intArg("freq_hz", 880), intArg("ms", 150))
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "esp32_omni_record":
		oc := s.omniClient(strArg("host", ""))
		res, err := oc.RecordWav(floatArg("seconds", 3.0), strArg("out_path", "/tmp/esp32-omni-rec.wav"))
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "esp32_omni_lamp":
		oc := s.omniClient(strArg("host", ""))
		duty := -1
		if _, ok := args["duty"]; ok {
			duty = intArg("duty", 255)
		}
		res, err := oc.Lamp(boolArg("on", true), duty)
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	case "esp32_omni_selftest":
		oc := s.omniClient(strArg("host", ""))
		res, err := oc.SelfTest()
		if err != nil {
			return textResult(err.Error(), true)
		}
		return jsonTextResult(res, false)

	default:
		return textResult("unknown tool: "+name, true)
	}
}

func (s *Server) newRunner(engine string) *macro.Runner {
	return &macro.Runner{
		ADB:           s.ADB,
		Dev:           s.Dev,
		ESP:           s.ESP,
		Serial:        s.Serial,
		DefaultEngine: engine,
	}
}

func objSchema(required []string, props map[string]any) map[string]any {
	if required == nil {
		required = []string{}
	}
	return map[string]any{
		"type":       "object",
		"properties": props,
		"required":   required,
	}
}

func marshalRaw(v any) json.RawMessage {
	b, _ := json.Marshal(v)
	return b
}

func textResult(msg string, isErr bool) map[string]any {
	return map[string]any{
		"content": []map[string]any{
			{"type": "text", "text": msg},
		},
		"isError": isErr,
	}
}

func jsonTextResult(v any, isErr bool) map[string]any {
	b, _ := json.Marshal(v)
	return textResult(string(b), isErr)
}
