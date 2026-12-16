package macro

import (
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"
	"unicode"

	"phone-turbo/internal/adb"
	"phone-turbo/internal/device"
	"phone-turbo/internal/esp32"
)

// Runner 封装一次批处理宏执行所需的全部引擎上下文（全程复用长连接）。
type Runner struct {
	ADB           *adb.Client
	Dev           *device.Client
	ESP           *esp32.Client
	Serial        string
	DefaultEngine string // "daemon" | "adb" | "esp32"
	screenW       int
	screenH       int
}

// Run 执行分号分隔的批处理动作宏。
// 示例：
//
//	open soul; wait-tap 跳过 2.5; ui
//	open qqmail; wait-text 收件箱 3; tap-text-if 跳过; ui
func (r *Runner) Run(script string) ([]map[string]any, error) {
	rawSteps := splitSteps(script)
	results := make([]map[string]any, 0, len(rawSteps))

	for _, rawStep := range rawSteps {
		toks, err := splitShellTokens(rawStep)
		if err != nil {
			return results, fmt.Errorf("宏语法解析失败 (%s): %w", rawStep, err)
		}
		if len(toks) == 0 {
			continue
		}

		// 提取单步引擎覆盖参数
		stepEngine := r.DefaultEngine
		filtered := make([]string, 0, len(toks))
		for _, tk := range toks {
			switch tk {
			case "--daemon":
				stepEngine = "daemon"
			case "--adb":
				stepEngine = "adb"
			case "--esp32":
				stepEngine = "esp32"
			default:
				filtered = append(filtered, tk)
			}
		}
		if len(filtered) == 0 {
			continue
		}

		act := strings.ToLower(filtered[0])
		stepRes := map[string]any{"step": rawStep}

		switch act {
		case "wait":
			sec, err := strconv.ParseFloat(requireArg(filtered, 1, rawStep), 64)
			if err != nil {
				return results, err
			}
			time.Sleep(time.Duration(sec * float64(time.Second)))
			stepRes["ok"] = true
			stepRes["slept_s"] = sec

		case "open", "open-wait":
			serial, err := r.ensureSerial()
			if err != nil {
				return results, err
			}
			waitLaunch := act == "open-wait"
			res, err := r.ADB.OpenApp(serial, requireArg(filtered, 1, rawStep), waitLaunch)
			if err != nil {
				return results, err
			}
			mergeMap(stepRes, res)

		case "tap":
			x, err1 := strconv.Atoi(requireArg(filtered, 1, rawStep))
			y, err2 := strconv.Atoi(requireArg(filtered, 2, rawStep))
			if err1 != nil || err2 != nil {
				return results, fmt.Errorf("tap 坐标无效: %s", rawStep)
			}
			holdMs := 8
			if len(filtered) > 3 {
				if v, e := strconv.Atoi(filtered[3]); e == nil && v > 0 {
					holdMs = v
				}
			}
			count := 1
			if len(filtered) > 4 {
				if v, e := strconv.Atoi(filtered[4]); e == nil && v > 0 {
					count = v
				}
			}
			res, err := r.doMultiTap(x, y, holdMs, count, stepEngine)
			if err != nil {
				return results, err
			}
			mergeMap(stepRes, res)

		case "tap-text", "tap-text-if":
			kw := requireArg(filtered, 1, rawStep)
			idx := 0
			holdMs := 8
			for i := 2; i < len(filtered); i++ {
				if filtered[i] == "--hold" && i+1 < len(filtered) {
					if v, e := strconv.Atoi(filtered[i+1]); e == nil && v > 0 {
						holdMs = v
					}
					i++
					continue
				}
				if v, e := strconv.Atoi(filtered[i]); e == nil {
					idx = v
				}
			}
			optional := act == "tap-text-if"
			res, err := r.doTapText(kw, idx, optional, holdMs, stepEngine)
			if err != nil {
				return results, err
			}
			mergeMap(stepRes, res)

		case "wait-text", "wait-tap":
			kw := requireArg(filtered, 1, rawStep)
			timeoutSec := 5.0
			if len(filtered) > 2 {
				if v, err := strconv.ParseFloat(filtered[2], 64); err == nil {
					timeoutSec = v
				}
			}
			idx := 0
			if len(filtered) > 3 {
				idx, _ = strconv.Atoi(filtered[3])
			}
			doTap := act == "wait-tap"
			if doTap && stepEngine == "esp32" {
				// 混合防风控模式：手机本地 5ms 级等待出现 -> ESP32 物理蓝牙笔执行点击
				wres, err := r.Dev.WaitText(kw, int(timeoutSec*1000), false, idx)
				if err != nil {
					return results, err
				}
				tx := int(wres["x"].(float64))
				ty := int(wres["y"].(float64))
				tres, err := r.doTap(tx, ty, 8, "esp32")
				if err != nil {
					return results, err
				}
				mergeMap(stepRes, wres)
				mergeMap(stepRes, tres)
			} else {
				res, err := r.Dev.WaitText(kw, int(timeoutSec*1000), doTap, idx)
				if err != nil {
					return results, err
				}
				mergeMap(stepRes, res)
			}

		case "wait-gone":
			kw := requireArg(filtered, 1, rawStep)
			timeoutSec := 5.0
			if len(filtered) > 2 {
				if v, err := strconv.ParseFloat(filtered[2], 64); err == nil {
					timeoutSec = v
				}
			}
			res, err := r.Dev.WaitGone(kw, int(timeoutSec*1000))
			if err != nil {
				return results, err
			}
			mergeMap(stepRes, res)

		case "swipe":
			x1, _ := strconv.Atoi(requireArg(filtered, 1, rawStep))
			y1, _ := strconv.Atoi(requireArg(filtered, 2, rawStep))
			x2, _ := strconv.Atoi(requireArg(filtered, 3, rawStep))
			y2, _ := strconv.Atoi(requireArg(filtered, 4, rawStep))
			dur := 180
			if len(filtered) > 5 {
				dur, _ = strconv.Atoi(filtered[5])
			}
			res, err := r.doSwipe(x1, y1, x2, y2, dur, stepEngine)
			if err != nil {
				return results, err
			}
			mergeMap(stepRes, res)

		case "home", "back", "enter", "wake", "key":
			k := act
			if act == "key" {
				k = requireArg(filtered, 1, rawStep)
			}
			res, err := r.doKey(k, stepEngine)
			if err != nil {
				return results, err
			}
			mergeMap(stepRes, res)

		case "text":
			content := strings.Join(filtered[1:], " ")
			res, err := r.Dev.Text(content)
			if err != nil {
				return results, err
			}
			mergeMap(stepRes, res)

		case "scroll-to":
			kw := requireArg(filtered, 1, rawStep)
			if kw == "" {
				return results, fmt.Errorf("scroll-to 缺少关键词")
			}
			maxSwipes := 8
			doTap := false
			for i := 2; i < len(filtered); i++ {
				if filtered[i] == "--tap" {
					doTap = true
					continue
				}
				if v, e := strconv.Atoi(filtered[i]); e == nil && v > 0 {
					maxSwipes = v
				}
			}
			tStart := time.Now()
			swipesDone := 0
			found := false
			matched := ""
			fx, fy := 0, 0
			for attempt := 0; attempt <= maxSwipes; attempt++ {
				resp, err := r.Dev.Find(kw)
				if err != nil {
					return results, err
				}
				if len(resp.Nodes) > 0 {
					n := resp.Nodes[0]
					found = true
					matched = n.Label
					fx, fy = n.X, n.Y
					swipesDone = attempt
					break
				}
				if attempt == maxSwipes {
					break
				}
				w, h := r.screenDims()
				cx := w / 2
				x2 := cx + (attempt%2)*8 - 4
				if _, err := r.Dev.Swipe(cx, int(float64(h)*0.72), x2, int(float64(h)*0.30), 320, true); err != nil {
					return results, err
				}
				time.Sleep(320 * time.Millisecond)
			}
			if !found {
				return results, fmt.Errorf("滚动 %d 次未找到包含 '%s' 的控件", maxSwipes, kw)
			}
			if doTap {
				if _, err := r.doTap(fx, fy, 8, stepEngine); err != nil {
					return results, err
				}
			}
			stepRes["ok"] = true
			stepRes["swipes"] = swipesDone
			stepRes["matched"] = matched
			stepRes["x"] = fx
			stepRes["y"] = fy
			stepRes["tapped"] = doTap
			stepRes["elapsed_ms"] = time.Since(tStart).Milliseconds()

		case "swipe-dir":
			dir := strings.ToLower(requireArg(filtered, 1, rawStep))
			scale := 0.5
			dur := 300
			for i := 2; i < len(filtered); i++ {
				if filtered[i] == "--ms" && i+1 < len(filtered) {
					if v, e := strconv.Atoi(filtered[i+1]); e == nil && v > 0 {
						dur = v
					}
					i++
					continue
				}
				if v, e := strconv.ParseFloat(filtered[i], 64); e == nil && v > 0.05 && v <= 0.95 {
					scale = v
				}
			}
			w, h := r.screenDims()
			cx, cy := w/2, h/2
			var x1, y1, x2, y2 int
			switch dir {
			case "up":
				dy := int(float64(h) * scale)
				x1, x2, y1, y2 = cx, cx, cy+dy/2, cy-dy/2
			case "down":
				dy := int(float64(h) * scale)
				x1, x2, y1, y2 = cx, cx, cy-dy/2, cy+dy/2
			case "left":
				dx := int(float64(w) * scale)
				x1, x2, y1, y2 = cx+dx/2, cx-dx/2, cy, cy
			case "right":
				dx := int(float64(w) * scale)
				x1, x2, y1, y2 = cx-dx/2, cx+dx/2, cy, cy
			default:
				return results, fmt.Errorf("swipe-dir 方向无效: %s（支持 up/down/left/right）", dir)
			}
			res, err := r.doSwipe(x1, y1, x2, y2, dur, stepEngine)
			if err != nil {
				return results, err
			}
			mergeMap(stepRes, res)

		case "url", "open-url":
			rawURL := requireArg(filtered, 1, rawStep)
			if rawURL == "" {
				return results, fmt.Errorf("url 缺少地址")
			}
			serial, err := r.ensureSerial()
			if err != nil {
				return results, err
			}
			out, err := r.ADB.OpenURL(serial, rawURL, 8*time.Second)
			if err != nil {
				return results, err
			}
			stepRes["ok"] = true
			stepRes["url"] = rawURL
			stepRes["out"] = out

		case "wait-stable":
			timeoutSec := 3.0
			quietMs := 350
			for i := 1; i < len(filtered); i++ {
				if filtered[i] == "--timeout" && i+1 < len(filtered) {
					timeoutSec, _ = strconv.ParseFloat(filtered[i+1], 64)
					i++
					continue
				}
				if filtered[i] == "--quiet-ms" && i+1 < len(filtered) {
					quietMs, _ = strconv.Atoi(filtered[i+1])
					i++
					continue
				}
				if v, err := strconv.ParseFloat(filtered[i], 64); err == nil && v > 0 {
					timeoutSec = v
				}
			}
			el, stable, err := r.Dev.WaitStable(int(timeoutSec*1000), quietMs)
			if err != nil {
				return results, err
			}
			stepRes["ok"] = true
			stepRes["stable"] = stable
			stepRes["elapsed_ms"] = el

		case "dismiss":
			cands := []string{"跳过", "关闭", "我知道了", "知道了", "以后再说", "暂不更新", "取消",
				"仅在使用中允许", "使用时允许", "始终允许", "允许", "同意", "好的"}
			for _, extra := range filtered[1:] {
				if extra != "" {
					cands = append([]string{extra}, cands...)
				}
			}
			dismissed := ""
			for _, txt := range cands {
				res, err := r.Dev.TapText(txt, 0, true)
				if err != nil {
					continue
				}
				if skipped, _ := res["skipped"].(bool); skipped {
					continue
				}
				dismissed = txt
				break
			}
			stepRes["ok"] = true
			stepRes["dismissed"] = dismissed

		case "ui":
			resp, err := r.Dev.UI(false, false)
			if err != nil {
				return results, err
			}
			items := make([]string, 0, len(resp.Nodes))
			for _, n := range resp.Nodes {
				if n.Label != "" {
					star := ""
					if n.Clickable {
						star = "*"
					}
					items = append(items, fmt.Sprintf("(%d,%d)%s %s", n.X, n.Y, star, n.Label))
				}
			}
			stepRes["ok"] = true
			stepRes["dump_ms"] = resp.ElapsedMs
			stepRes["count"] = len(items)
			stepRes["items"] = items

		case "find":
			kw := requireArg(filtered, 1, rawStep)
			resp, err := r.Dev.Find(kw)
			if err != nil {
				return results, err
			}
			items := make([]string, 0, len(resp.Nodes))
			for _, n := range resp.Nodes {
				items = append(items, fmt.Sprintf("(%d,%d) %s", n.X, n.Y, n.Label))
			}
			stepRes["ok"] = true
			stepRes["elapsed_ms"] = resp.ElapsedMs
			stepRes["count"] = len(items)
			stepRes["items"] = items

		case "info", "current":
			info, err := r.Dev.Info()
			if err != nil {
				return results, err
			}
			stepRes["ok"] = true
			stepRes["width"] = info.Width
			stepRes["height"] = info.Height
			stepRes["awake"] = info.Awake
			stepRes["package"] = info.Package
			stepRes["elapsed_ms"] = info.ElapsedMs

		case "shot":
			outPath := "/tmp/phone-turbo-shot.jpg"
			if len(filtered) > 1 {
				outPath = filtered[1]
			}
			t0 := time.Now()
			jpg, err := r.Dev.Shot(960, 72)
			if err != nil {
				return results, err
			}
			_ = os.MkdirAll(filepath.Dir(outPath), 0o755)
			if err := os.WriteFile(outPath, jpg, 0o644); err != nil {
				return results, err
			}
			stepRes["ok"] = true
			stepRes["engine"] = "daemon"
			stepRes["path"] = outPath
			stepRes["size_kb"] = float64(len(jpg)) / 1024.0
			stepRes["elapsed_ms"] = time.Since(t0).Milliseconds()

		default:
			return results, fmt.Errorf("未知宏指令: %s", rawStep)
		}

		results = append(results, stepRes)
	}
	return results, nil
}

func (r *Runner) ensureSerial() (string, error) {
	if r.Serial != "" {
		return r.Serial, nil
	}
	s, err := r.ADB.PickSerial("")
	if err != nil {
		return "", err
	}
	r.Serial = s
	return s, nil
}

func (r *Runner) screenDims() (int, int) {
	if r.screenW > 0 && r.screenH > 0 {
		return r.screenW, r.screenH
	}
	if r.Dev != nil {
		if info, err := r.Dev.Info(); err == nil && info.Width > 0 && info.Height > 0 {
			r.screenW, r.screenH = info.Width, info.Height
			return r.screenW, r.screenH
		}
	}
	return 10000, 10000
}

func (r *Runner) validateCoords(x, y int) error {
	w, h := r.screenDims()
	if w > 0 && h > 0 && (x < 0 || y < 0 || x >= w || y >= h) {
		return fmt.Errorf("坐标越界: (%d,%d) 超出屏幕 %dx%d", x, y, w, h)
	}
	return nil
}

func (r *Runner) doTap(x, y, holdMs int, eng string) (map[string]any, error) {
	if holdMs <= 0 {
		holdMs = 8
	}
	if eng != "daemon" {
		if err := r.validateCoords(x, y); err != nil {
			return nil, err
		}
	}
	t0 := time.Now()
	switch eng {
	case "esp32":
		w, h := r.screenDims()
		res, err := r.ESP.RPC(map[string]any{
			"cmd":     "tap",
			"pts":     []float64{float64(x), float64(y)},
			"width":   w,
			"height":  h,
			"hold_ms": holdMs,
		}, 8*time.Second)
		if err != nil {
			return nil, err
		}
		if res["status"] != "ok" && res["ok"] != true {
			return nil, fmt.Errorf("ESP32 点击失败: %v", res)
		}
		return map[string]any{"ok": true, "engine": "esp32", "x": x, "y": y, "hold_ms": holdMs, "elapsed_ms": time.Since(t0).Milliseconds()}, nil
	case "adb":
		serial, err := r.ensureSerial()
		if err != nil {
			return nil, err
		}
		cmd := fmt.Sprintf("input tap %d %d", x, y)
		if holdMs > 20 {
			cmd = fmt.Sprintf("input swipe %d %d %d %d %d", x, y, x, y, holdMs)
		}
		_, err = r.ADB.Shell(serial, cmd, 5*time.Second+time.Duration(holdMs)*time.Millisecond)
		if err != nil {
			return nil, err
		}
		return map[string]any{"ok": true, "engine": "adb", "x": x, "y": y, "elapsed_ms": time.Since(t0).Milliseconds()}, nil
	default:
		if holdMs > 8 {
			return r.Dev.TapHold(x, y, holdMs)
		}
		return r.Dev.Tap(x, y)
	}
}

func (r *Runner) doMultiTap(x, y, holdMs, count int, eng string) (map[string]any, error) {
	if count <= 1 {
		return r.doTap(x, y, holdMs, eng)
	}
	if count > 5 {
		count = 5
	}
	if eng == "daemon" {
		return r.Dev.TapMulti(x, y, holdMs, count)
	}
	var last map[string]any
	var err error
	for i := 0; i < count; i++ {
		last, err = r.doTap(x, y, holdMs, eng)
		if err != nil {
			return nil, err
		}
		if i+1 < count {
			time.Sleep(80 * time.Millisecond)
		}
	}
	if last != nil {
		last["count"] = count
	}
	return last, nil
}

func (r *Runner) doTapText(kw string, idx int, optional bool, holdMs int, eng string) (map[string]any, error) {
	if holdMs <= 0 {
		holdMs = 8
	}
	if eng == "esp32" {
		// L5 极速定位 (5ms) + ESP32 物理蓝牙笔防风控点击
		resp, err := r.Dev.Find(kw)
		if err != nil {
			return nil, err
		}
		if len(resp.Nodes) <= idx {
			if optional {
				return map[string]any{"ok": true, "skipped": true, "keyword": kw, "find_ms": resp.ElapsedMs}, nil
			}
			return nil, fmt.Errorf("未找到包含 '%s' 的控件（find %dms）", kw, resp.ElapsedMs)
		}
		target := resp.Nodes[idx]
		tres, err := r.doTap(target.X, target.Y, holdMs, "esp32")
		if err != nil {
			return nil, err
		}
		tres["matched"] = target.Label
		tres["find_ms"] = resp.ElapsedMs
		return tres, nil
	}
	return r.Dev.TapTextHold(kw, idx, optional, holdMs)
}

func (r *Runner) doSwipe(x1, y1, x2, y2, dur int, eng string) (map[string]any, error) {
	if eng != "daemon" {
		if err := r.validateCoords(x1, y1); err != nil {
			return nil, err
		}
		if err := r.validateCoords(x2, y2); err != nil {
			return nil, err
		}
	}
	t0 := time.Now()
	switch eng {
	case "esp32":
		w, h := r.screenDims()
		res, err := r.ESP.RPC(map[string]any{
			"cmd":    "swipe",
			"pts":    []float64{float64(x1), float64(y1), float64(x2), float64(y2)},
			"width":  w,
			"height": h,
			"dur_ms": dur,
			"flick":  dur <= 200,
		}, 8*time.Second)
		if err != nil {
			return nil, err
		}
		if res["status"] != "ok" && res["ok"] != true {
			return nil, fmt.Errorf("ESP32 滑动失败: %v", res)
		}
		return map[string]any{"ok": true, "engine": "esp32", "elapsed_ms": time.Since(t0).Milliseconds()}, nil
	case "adb":
		serial, err := r.ensureSerial()
		if err != nil {
			return nil, err
		}
		_, err = r.ADB.Shell(serial, fmt.Sprintf("input swipe %d %d %d %d %d", x1, y1, x2, y2, dur), 5*time.Second)
		if err != nil {
			return nil, err
		}
		return map[string]any{"ok": true, "engine": "adb", "elapsed_ms": time.Since(t0).Milliseconds()}, nil
	default:
		return r.Dev.Swipe(x1, y1, x2, y2, dur, true)
	}
}

func (r *Runner) doKey(k string, eng string) (map[string]any, error) {
	t0 := time.Now()
	kl := strings.ToLower(k)
	switch eng {
	case "esp32":
		var payload map[string]any
		switch kl {
		case "home":
			payload = map[string]any{"cmd": "button", "text": "HOME"}
		case "back", "esc":
			payload = map[string]any{"cmd": "keys", "text": "esc"}
		default:
			payload = map[string]any{"cmd": "keys", "text": kl}
		}
		res, err := r.ESP.RPC(payload, 8*time.Second)
		if err != nil {
			return nil, err
		}
		if res["status"] != "ok" {
			return nil, fmt.Errorf("ESP32 按键失败: %v", res)
		}
		return map[string]any{"ok": true, "engine": "esp32", "key": kl, "elapsed_ms": time.Since(t0).Milliseconds()}, nil
	case "adb":
		serial, err := r.ensureSerial()
		if err != nil {
			return nil, err
		}
		kc := map[string]string{
			"home":  "KEYCODE_HOME",
			"back":  "KEYCODE_BACK",
			"esc":   "KEYCODE_BACK",
			"enter": "KEYCODE_ENTER",
			"wake":  "KEYCODE_WAKEUP",
		}[kl]
		if kc == "" {
			kc = k
		}
		_, err = r.ADB.Shell(serial, "input keyevent "+kc, 5*time.Second)
		if err != nil {
			return nil, err
		}
		return map[string]any{"ok": true, "engine": "adb", "key": kl, "elapsed_ms": time.Since(t0).Milliseconds()}, nil
	default:
		return r.Dev.Key(kl)
	}
}

func requireArg(toks []string, idx int, raw string) string {
	if idx < len(toks) {
		return toks[idx]
	}
	return ""
}

func mergeMap(dst, src map[string]any) {
	for k, v := range src {
		dst[k] = v
	}
}

// splitSteps 按引号外的分号切分宏步骤。
func splitSteps(s string) []string {
	var out []string
	var cur strings.Builder
	var quote rune
	for _, r := range s {
		if quote != 0 {
			if r == quote {
				quote = 0
			}
			cur.WriteRune(r)
			continue
		}
		if r == '\'' || r == '"' {
			quote = r
			cur.WriteRune(r)
			continue
		}
		if r == ';' {
			if st := strings.TrimSpace(cur.String()); st != "" {
				out = append(out, st)
			}
			cur.Reset()
			continue
		}
		cur.WriteRune(r)
	}
	if st := strings.TrimSpace(cur.String()); st != "" {
		out = append(out, st)
	}
	return out
}

// splitShellTokens 轻量 shlex 风格分词，支持单双引号与反斜杠转义。
func splitShellTokens(s string) ([]string, error) {
	var out []string
	var cur strings.Builder
	var quote rune
	escaped := false
	inToken := false

	for _, r := range s {
		if escaped {
			cur.WriteRune(r)
			escaped = false
			inToken = true
			continue
		}
		if r == '\\' && quote != '\'' {
			escaped = true
			inToken = true
			continue
		}
		if quote != 0 {
			if r == quote {
				quote = 0
			} else {
				cur.WriteRune(r)
			}
			continue
		}
		if r == '\'' || r == '"' {
			quote = r
			inToken = true
			continue
		}
		if unicode.IsSpace(r) {
			if inToken {
				out = append(out, cur.String())
				cur.Reset()
				inToken = false
			}
			continue
		}
		cur.WriteRune(r)
		inToken = true
	}
	if quote != 0 {
		return nil, fmt.Errorf("未闭合的引号: %c", quote)
	}
	if inToken {
		out = append(out, cur.String())
	}
	return out, nil
}
