package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"

	"phone-turbo/internal/adb"
	"phone-turbo/internal/device"
	"phone-turbo/internal/douyin"
	"phone-turbo/internal/esp32"
	"phone-turbo/internal/macro"
	"phone-turbo/internal/mcpserver"
)

const Version = "2.0.0-L5"

type globalOpts struct {
	Serial string
	Engine string // "daemon" (default L5) | "adb" | "esp32"
	Port   int
}

func main() {
	os.Exit(run(os.Args[1:]))
}

func run(args []string) int {
	opts, cmd, rest := parseGlobalFlags(args)
	if cmd == "" || cmd == "-h" || cmd == "--help" || cmd == "help" {
		printUsage()
		return 0
	}
	if cmd == "version" || cmd == "--version" || cmd == "-v" {
		printJSON(map[string]any{"version": Version, "dex_hash": device.EmbeddedHash()})
		return 0
	}

	adbCli := adb.NewClient()
	devCli := device.NewClient(adbCli, opts.Serial, opts.Port)
	defer devCli.Close()
	espCli := esp32.NewClient()

	var err error
	switch cmd {
	case "status":
		err = cmdStatus(adbCli, devCli, espCli)
	case "reconnect":
		err = cmdReconnect(adbCli, devCli)
	case "wifi-adb":
		var res map[string]any
		res, err = adbCli.SetupWifiADB(opts.Serial)
		if err == nil {
			printJSON(res)
		}
	case "pair-wireless":
		err = cmdPairWireless(rest)
	case "server":
		err = cmdServer(devCli, rest)
	case "apps":
		err = cmdApps(adbCli, opts.Serial, rest)
	case "open":
		err = cmdOpen(adbCli, opts.Serial, rest)
	case "info", "current":
		var info *device.InfoResp
		info, err = devCli.Info()
		if err == nil {
			printJSON(info)
		}
	case "ui":
		err = cmdUI(devCli, rest)
	case "find":
		err = cmdFind(devCli, rest)
	case "tap":
		err = cmdTap(adbCli, devCli, espCli, opts, rest)
	case "tap-text":
		err = cmdTapText(adbCli, devCli, espCli, opts, rest)
	case "tap-id":
		err = cmdTapID(adbCli, devCli, espCli, opts, rest)
	case "scroll-to":
		err = cmdScrollTo(adbCli, devCli, espCli, opts, rest)
	case "swipe-dir":
		err = cmdSwipeDir(adbCli, devCli, espCli, opts, rest)
	case "url", "open-url":
		err = cmdOpenURL(adbCli, opts, rest)
	case "logcat":
		err = cmdLogcat(adbCli, opts, rest)
	case "wait-stable":
		err = cmdWaitStable(devCli, rest)
	case "dismiss":
		err = cmdDismiss(adbCli, devCli, espCli, opts, rest)
	case "shell":
		err = cmdShell(adbCli, opts, rest)
	case "app-stop":
		err = cmdAppAction(adbCli, opts, "stop", rest)
	case "app-clear":
		err = cmdAppAction(adbCli, opts, "clear", rest)
	case "app-uninstall":
		err = cmdAppAction(adbCli, opts, "uninstall", rest)
	case "app-install":
		err = cmdAppInstall(adbCli, opts, rest)
	case "record-screen":
		err = cmdRecordScreen(adbCli, opts, rest)
	case "wait-text":
		err = cmdWaitText(devCli, rest)
	case "wait-gone":
		err = cmdWaitGone(devCli, rest)
	case "swipe":
		err = cmdSwipe(adbCli, devCli, espCli, opts, rest)
	case "key":
		err = cmdKey(adbCli, devCli, espCli, opts, rest)
	case "text":
		if len(rest) == 0 {
			err = errors.New("用法: phone-turbo text <文本内容>")
		} else {
			var res map[string]any
			res, err = devCli.Text(strings.Join(rest, " "))
			if err == nil {
				printJSON(res)
			}
		}
	case "shot":
		err = cmdShot(adbCli, devCli, opts, rest)
	case "macro":
		err = cmdMacro(adbCli, devCli, espCli, opts, rest)
	case "douyin":
		err = cmdDouyin(adbCli, devCli, opts.Serial, rest)
	case "omni":
		err = cmdOmni(rest)
	case "mcp":
		srv := mcpserver.New(Version, adbCli, devCli, espCli, opts.Serial)
		err = srv.ServeStdio(os.Stdin, os.Stdout)
	default:
		err = fmt.Errorf("未知子命令: %s（运行 `phone-turbo --help` 查看帮助）", cmd)
	}

	if err != nil {
		b, _ := json.Marshal(map[string]any{"ok": false, "error": err.Error()})
		fmt.Fprintln(os.Stderr, string(b))
		return 1
	}
	return 0
}

func parseGlobalFlags(args []string) (globalOpts, string, []string) {
	opts := globalOpts{Engine: "daemon", Port: device.DefaultPort}
	i := 0
	for i < len(args) {
		a := args[i]
		switch {
		case a == "-s" || a == "--serial":
			if i+1 < len(args) {
				opts.Serial = args[i+1]
				i += 2
				continue
			}
		case strings.HasPrefix(a, "--serial="):
			opts.Serial = strings.TrimPrefix(a, "--serial=")
			i++
			continue
		case a == "--adb":
			opts.Engine = "adb"
			i++
			continue
		case a == "--esp32":
			opts.Engine = "esp32"
			i++
			continue
		case a == "--daemon" || a == "--l5" || a == "--auto":
			opts.Engine = "daemon"
			i++
			continue
		case a == "--port":
			if i+1 < len(args) {
				opts.Port, _ = strconv.Atoi(args[i+1])
				i += 2
				continue
			}
		default:
			return opts, a, args[i+1:]
		}
		i++
	}
	return opts, "", nil
}

// cmdStatus 并发探测 ADB 真机、手机端 L5 常驻内核和 ESP32 蓝牙笔（总耗时 <380ms，原 v1 为 8083ms）。
func cmdStatus(adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client) error {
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
		allDevs, devErr = adbCli.Devices()
		for _, d := range allDevs {
			if d.State == "device" && !d.IsEmulator {
				realDevs = append(realDevs, d)
			}
		}
	}()
	go func() {
		defer wg.Done()
		if full, ok := devCli.TryQuickInfo(); ok {
			l5Status = full
			return
		}
		l5Status = map[string]any{"ok": false, "status": "standby", "hint": "首次执行操控命令或 `phone-turbo server start` 将在 ~300ms 内自动拉起"}
	}()
	go func() {
		defer wg.Done()
		espStatus = espCli.InfoQuick()
	}()
	wg.Wait()

	out := map[string]any{
		"version":          Version,
		"elapsed_ms":       time.Since(t0).Milliseconds(),
		"adb_real_devices": realDevs,
		"adb_all_devices":  allDevs,
		"l5_daemon":        l5Status,
		"esp32":            espStatus,
	}
	if devErr != nil {
		out["adb_error"] = devErr.Error()
	}
	printJSONIndent(out)
	return nil
}

func cmdReconnect(adbCli *adb.Client, devCli *device.Client) error {
	res, err := adbCli.Reconnect()
	if err != nil {
		return err
	}
	// 重连成功后顺手预热手机端 L5 常驻内核
	var l5Ready bool
	if res.OK && len(res.RealDevices) > 0 {
		if err := devCli.EnsureReady(false); err == nil {
			l5Ready = true
		}
	}
	out := map[string]any{
		"ok":           res.OK,
		"subnet":       res.Subnet,
		"local_ip":     res.LocalIP,
		"fast_path":    res.FastPath,
		"hits":         res.Hits,
		"connected":    res.Connected,
		"real_devices": res.RealDevices,
		"l5_ready":     l5Ready,
		"elapsed_ms":   res.ElapsedMs,
	}
	printJSONIndent(out)
	return nil
}

func cmdPairWireless(rest []string) error {
	if len(rest) < 2 {
		return errors.New("用法: phone-turbo pair-wireless <pair_ip:port> <6位配对码> [connect_ip:port]")
	}
	pairOut, pairErr := exec.Command("adb", "pair", rest[0], rest[1]).CombinedOutput()
	out := map[string]any{
		"pair_ok":  pairErr == nil,
		"pair_out": strings.TrimSpace(string(pairOut)),
	}
	if len(rest) >= 3 {
		connOut, connErr := exec.Command("adb", "connect", rest[2]).CombinedOutput()
		out["connect_ok"] = connErr == nil
		out["connect_out"] = strings.TrimSpace(string(connOut))
	}
	printJSONIndent(out)
	return pairErr
}

func cmdServer(devCli *device.Client, rest []string) error {
	action := "status"
	if len(rest) > 0 {
		action = strings.ToLower(rest[0])
	}
	t0 := time.Now()
	switch action {
	case "start":
		if err := devCli.EnsureReady(false); err != nil {
			return err
		}
		info, err := devCli.Info()
		if err != nil {
			return err
		}
		printJSON(map[string]any{"ok": true, "action": "start", "elapsed_ms": time.Since(t0).Milliseconds(), "info": info})
	case "restart":
		if err := devCli.EnsureReady(true); err != nil {
			return err
		}
		info, err := devCli.Info()
		if err != nil {
			return err
		}
		printJSON(map[string]any{"ok": true, "action": "restart", "elapsed_ms": time.Since(t0).Milliseconds(), "info": info})
	case "stop":
		if err := devCli.Stop(); err != nil {
			return err
		}
		printJSON(map[string]any{"ok": true, "action": "stop", "elapsed_ms": time.Since(t0).Milliseconds()})
	case "status":
		if info, ok := devCli.TryQuickInfo(); ok {
			printJSON(info)
			return nil
		}
		printJSON(map[string]any{"ok": false, "running": false, "dex_hash": device.EmbeddedHash()})
	default:
		return fmt.Errorf("未知 server 操作: %s（支持 start / stop / restart / status）", action)
	}
	return nil
}

func cmdApps(adbCli *adb.Client, explicitSerial string, rest []string) error {
	refresh := false
	filter := ""
	for i := 0; i < len(rest); i++ {
		switch rest[i] {
		case "--refresh":
			refresh = true
		case "--filter":
			if i+1 < len(rest) {
				filter = strings.ToLower(rest[i+1])
				i++
			}
		}
	}
	serial, err := adbCli.PickSerial(explicitSerial)
	if err != nil {
		return err
	}
	t0 := time.Now()
	cache, err := adbCli.LoadOrRefreshAppCache(serial, refresh)
	if err != nil {
		return err
	}
	var pkgs []string
	for pkg := range cache.Activities {
		if filter == "" || strings.Contains(strings.ToLower(pkg), filter) {
			pkgs = append(pkgs, pkg)
		}
	}
	sort.Strings(pkgs)
	fmt.Printf("# Apps (%d/%d) | %dms | cached_at=%s\n", len(pkgs), len(cache.Activities),
		time.Since(t0).Milliseconds(), time.Unix(cache.UpdatedAt, 0).Format("2006-01-02 15:04:05"))
	for _, p := range pkgs {
		fmt.Printf("%-40s %s\n", p, cache.Activities[p])
	}
	return nil
}

func cmdOpen(adbCli *adb.Client, explicitSerial string, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo open <App名称或包名> [--nowait]")
	}
	waitLaunch := true
	appQuery := ""
	for _, a := range rest {
		if a == "--nowait" {
			waitLaunch = false
		} else if appQuery == "" {
			appQuery = a
		}
	}
	serial, err := adbCli.PickSerial(explicitSerial)
	if err != nil {
		return err
	}
	res, err := adbCli.OpenApp(serial, appQuery, waitLaunch)
	if err != nil {
		return err
	}
	printJSON(res)
	return nil
}

func cmdUI(devCli *device.Client, rest []string) error {
	filter := ""
	asJSON := false
	allWin := false
	includeEmpty := false
	for i := 0; i < len(rest); i++ {
		switch rest[i] {
		case "--filter":
			if i+1 < len(rest) {
				filter = strings.ToLower(rest[i+1])
				i++
			}
		case "--json":
			asJSON = true
		case "--all-windows":
			allWin = true
		case "--all":
			includeEmpty = true
		}
	}
	t0 := time.Now()
	resp, err := devCli.UI(includeEmpty, allWin)
	if err != nil {
		return err
	}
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
	totalMs := time.Since(t0).Milliseconds()
	if asJSON {
		printJSON(map[string]any{"dump_ms": resp.ElapsedMs, "total_ms": totalMs, "count": len(nodes), "nodes": nodes})
		return nil
	}
	fmt.Printf("# UI dump %dms (total %dms) | %d nodes (*=clickable)\n", resp.ElapsedMs, totalMs, len(nodes))
	for _, n := range nodes {
		if n.Label != "" {
			star := " "
			if n.Clickable {
				star = "*"
			}
			fmt.Printf("(%4d,%4d) %s %s\n", n.X, n.Y, star, n.Label)
		}
	}
	return nil
}

func cmdFind(devCli *device.Client, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo find <关键词>")
	}
	t0 := time.Now()
	resp, err := devCli.Find(rest[0])
	if err != nil {
		return err
	}
	printJSON(map[string]any{
		"ok":        true,
		"device_ms": resp.ElapsedMs,
		"total_ms":  time.Since(t0).Milliseconds(),
		"count":     resp.Count,
		"nodes":     resp.Nodes,
	})
	return nil
}

func cmdTap(adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client, opts globalOpts, rest []string) error {
	hold := 8
	count := 1
	var pos []string
	for i := 0; i < len(rest); i++ {
		if rest[i] == "--hold" && i+1 < len(rest) {
			hold, _ = strconv.Atoi(rest[i+1])
			i++
			continue
		}
		if rest[i] == "--count" && i+1 < len(rest) {
			count, _ = strconv.Atoi(rest[i+1])
			i++
			continue
		}
		pos = append(pos, rest[i])
	}
	if len(pos) < 2 {
		return errors.New("用法: phone-turbo tap <x> <y> [--hold ms] [--count 2]")
	}
	x, err1 := strconv.Atoi(pos[0])
	y, err2 := strconv.Atoi(pos[1])
	if err1 != nil || err2 != nil {
		return errors.New("坐标必须为整数")
	}
	if hold <= 0 {
		hold = 8
	}
	if count <= 0 {
		count = 1
	}
	r := &macro.Runner{ADB: adbCli, Dev: devCli, ESP: espCli, Serial: opts.Serial, DefaultEngine: opts.Engine}
	steps, err := r.Run(fmt.Sprintf("tap %d %d %d %d", x, y, hold, count))
	if err != nil {
		return err
	}
	printJSON(steps[0])
	return nil
}

func cmdShell(adbCli *adb.Client, opts globalOpts, rest []string) error {
	cmd := strings.TrimSpace(strings.Join(rest, " "))
	if cmd == "" {
		return errors.New("用法: phone-turbo shell <设备 shell 命令>")
	}
	serial, err := adbCli.PickSerial(opts.Serial)
	if err != nil {
		return err
	}
	t0 := time.Now()
	out, err := adbCli.Shell(serial, cmd, 15*time.Second)
	if err != nil {
		return err
	}
	if len(out) > 64*1024 {
		out = out[:64*1024] + "\n...[truncated]"
	}
	printJSON(map[string]any{"ok": true, "elapsed_ms": time.Since(t0).Milliseconds(), "output": out})
	return nil
}

func cmdAppAction(adbCli *adb.Client, opts globalOpts, action string, rest []string) error {
	if len(rest) == 0 {
		return fmt.Errorf("用法: phone-turbo app-%s <包名>", action)
	}
	serial, err := adbCli.PickSerial(opts.Serial)
	if err != nil {
		return err
	}
	out, err := adbCli.ManageApp(serial, action, rest[0], 15*time.Second)
	if err != nil {
		return err
	}
	printJSON(map[string]any{"ok": true, "action": action, "package": rest[0], "out": out})
	return nil
}

func cmdAppInstall(adbCli *adb.Client, opts globalOpts, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo app-install <本地 APK 路径>")
	}
	serial, err := adbCli.PickSerial(opts.Serial)
	if err != nil {
		return err
	}
	out, err := adbCli.InstallAPK(serial, rest[0], 60*time.Second)
	if err != nil {
		return err
	}
	printJSON(map[string]any{"ok": true, "action": "install", "apk": rest[0], "out": out})
	return nil
}

func cmdRecordScreen(adbCli *adb.Client, opts globalOpts, rest []string) error {
	seconds := 5
	bitRate := 4000000
	outPath := "/tmp/phone-screen.mp4"
	for i := 0; i < len(rest); i++ {
		switch rest[i] {
		case "--seconds":
			if i+1 < len(rest) {
				seconds, _ = strconv.Atoi(rest[i+1])
				i++
			}
		case "--bit-rate":
			if i+1 < len(rest) {
				bitRate, _ = strconv.Atoi(rest[i+1])
				i++
			}
		case "--out":
			if i+1 < len(rest) {
				outPath = rest[i+1]
				i++
			}
		}
	}
	serial, err := adbCli.PickSerial(opts.Serial)
	if err != nil {
		return err
	}
	res, err := adbCli.ScreenRecord(serial, seconds, bitRate, outPath)
	if err != nil {
		return err
	}
	printJSON(res)
	return nil
}

func cmdWaitStable(devCli *device.Client, rest []string) error {
	timeoutSec := 3.0
	quietMs := 350
	for i := 0; i < len(rest); i++ {
		switch rest[i] {
		case "--timeout":
			if i+1 < len(rest) {
				timeoutSec, _ = strconv.ParseFloat(rest[i+1], 64)
				i++
			}
		case "--quiet-ms":
			if i+1 < len(rest) {
				quietMs, _ = strconv.Atoi(rest[i+1])
				i++
			}
		}
	}
	el, stable, err := devCli.WaitStable(int(timeoutSec*1000), quietMs)
	if err != nil {
		return err
	}
	printJSON(map[string]any{"ok": true, "stable": stable, "elapsed_ms": el})
	return nil
}

func cmdDismiss(adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client, opts globalOpts, rest []string) error {
	items := []string{"dismiss"}
	for _, a := range rest {
		items = append(items, fmt.Sprintf("%q", a))
	}
	r := &macro.Runner{ADB: adbCli, Dev: devCli, ESP: espCli, Serial: opts.Serial, DefaultEngine: opts.Engine}
	steps, err := r.Run(strings.Join(items, " "))
	if err != nil {
		return err
	}
	printJSON(steps[0])
	return nil
}

func cmdTapText(adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client, opts globalOpts, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo tap-text <关键词> [--index 0] [--hold ms] [--optional]")
	}
	kw := rest[0]
	idx := 0
	hold := 8
	optional := false
	for i := 1; i < len(rest); i++ {
		switch rest[i] {
		case "--index":
			if i+1 < len(rest) {
				idx, _ = strconv.Atoi(rest[i+1])
				i++
			}
		case "--optional":
			optional = true
		case "--hold":
			if i+1 < len(rest) {
				if v, e := strconv.Atoi(rest[i+1]); e == nil && v > 0 {
					hold = v
				}
				i++
			}
		}
	}
	if opts.Engine == "esp32" {
		r := &macro.Runner{ADB: adbCli, Dev: devCli, ESP: espCli, Serial: opts.Serial, DefaultEngine: "esp32"}
		act := "tap-text"
		if optional {
			act = "tap-text-if"
		}
		steps, err := r.Run(fmt.Sprintf("%s %q %d --hold %d", act, kw, idx, hold))
		if err != nil {
			return err
		}
		printJSON(steps[0])
		return nil
	}
	res, err := devCli.TapTextHold(kw, idx, optional, hold)
	if err != nil {
		return err
	}
	printJSON(res)
	return nil
}

func cmdTapID(adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client, opts globalOpts, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo tap-id <resource-id> [--index 0] [--hold ms]")
	}
	resID := rest[0]
	idx := 0
	hold := 8
	for i := 1; i < len(rest); i++ {
		switch rest[i] {
		case "--index":
			if i+1 < len(rest) {
				idx, _ = strconv.Atoi(rest[i+1])
				i++
			}
		case "--hold":
			if i+1 < len(rest) {
				if v, e := strconv.Atoi(rest[i+1]); e == nil && v > 0 {
					hold = v
				}
				i++
			}
		}
	}
	resp, err := devCli.FindByRes(resID)
	if err != nil {
		return err
	}
	if len(resp.Nodes) <= idx {
		return fmt.Errorf("未找到资源ID '%s' 对应的控件（可见节点 %d 个，ui %dms）", resID, len(resp.Nodes), resp.ElapsedMs)
	}
	n := resp.Nodes[idx]
	r := &macro.Runner{ADB: adbCli, Dev: devCli, ESP: espCli, Serial: opts.Serial, DefaultEngine: opts.Engine}
	steps, err := r.Run(fmt.Sprintf("tap %d %d %d", n.X, n.Y, hold))
	if err != nil {
		return err
	}
	printJSON(map[string]any{
		"ok":          true,
		"resource_id": resID,
		"matched":     n.Label,
		"res":         n.Res,
		"x":           n.X,
		"y":           n.Y,
		"result":      steps[0],
	})
	return nil
}

func cmdScrollTo(adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client, opts globalOpts, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo scroll-to <关键词> [--max 8] [--tap]")
	}
	kw := rest[0]
	maxSwipes := 8
	doTap := false
	for i := 1; i < len(rest); i++ {
		switch rest[i] {
		case "--max":
			if i+1 < len(rest) {
				if v, e := strconv.Atoi(rest[i+1]); e == nil && v > 0 {
					maxSwipes = v
				}
				i++
			}
		case "--tap":
			doTap = true
		}
	}
	script := fmt.Sprintf("scroll-to %q %d", kw, maxSwipes)
	if doTap {
		script += " --tap"
	}
	r := &macro.Runner{ADB: adbCli, Dev: devCli, ESP: espCli, Serial: opts.Serial, DefaultEngine: opts.Engine}
	steps, err := r.Run(script)
	if err != nil {
		return err
	}
	printJSON(steps[0])
	return nil
}

func cmdSwipeDir(adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client, opts globalOpts, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo swipe-dir <up|down|left|right> [--scale 0.5] [--ms 300]")
	}
	dir := rest[0]
	scale := 0.5
	dur := 300
	for i := 1; i < len(rest); i++ {
		switch rest[i] {
		case "--scale":
			if i+1 < len(rest) {
				if v, e := strconv.ParseFloat(rest[i+1], 64); e == nil && v > 0.05 && v <= 0.95 {
					scale = v
				}
				i++
			}
		case "--ms":
			if i+1 < len(rest) {
				if v, e := strconv.Atoi(rest[i+1]); e == nil && v > 0 {
					dur = v
				}
				i++
			}
		}
	}
	r := &macro.Runner{ADB: adbCli, Dev: devCli, ESP: espCli, Serial: opts.Serial, DefaultEngine: opts.Engine}
	steps, err := r.Run(fmt.Sprintf("swipe-dir %s %g --ms %d", dir, scale, dur))
	if err != nil {
		return err
	}
	printJSON(steps[0])
	return nil
}

func cmdOpenURL(adbCli *adb.Client, opts globalOpts, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo url <url>")
	}
	serial, err := adbCli.PickSerial(opts.Serial)
	if err != nil {
		return err
	}
	t0 := time.Now()
	out, err := adbCli.OpenURL(serial, rest[0], 8*time.Second)
	if err != nil {
		return err
	}
	printJSON(map[string]any{"ok": true, "url": rest[0], "elapsed_ms": time.Since(t0).Milliseconds(), "out": out})
	return nil
}

func cmdLogcat(adbCli *adb.Client, opts globalOpts, rest []string) error {
	lines := 200
	filter := ""
	clear := false
	for i := 0; i < len(rest); i++ {
		switch rest[i] {
		case "--lines":
			if i+1 < len(rest) {
				lines, _ = strconv.Atoi(rest[i+1])
				i++
			}
		case "--filter":
			if i+1 < len(rest) {
				filter = rest[i+1]
				i++
			}
		case "--clear":
			clear = true
		}
	}
	serial, err := adbCli.PickSerial(opts.Serial)
	if err != nil {
		return err
	}
	if clear {
		if _, err := adbCli.Logcat(serial, 0, "", true, 5*time.Second); err != nil {
			return err
		}
		printJSON(map[string]any{"ok": true, "cleared": true})
		return nil
	}
	logLines, err := adbCli.Logcat(serial, lines, filter, false, 8*time.Second)
	if err != nil {
		return err
	}
	printJSON(map[string]any{"ok": true, "count": len(logLines), "lines": logLines})
	return nil
}

func cmdWaitText(devCli *device.Client, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo wait-text <关键词> [--timeout 5.0] [--tap] [--index 0]")
	}
	kw := rest[0]
	timeoutSec := 5.0
	doTap := false
	idx := 0
	for i := 1; i < len(rest); i++ {
		switch rest[i] {
		case "--timeout":
			if i+1 < len(rest) {
				timeoutSec, _ = strconv.ParseFloat(rest[i+1], 64)
				i++
			}
		case "--tap":
			doTap = true
		case "--index":
			if i+1 < len(rest) {
				idx, _ = strconv.Atoi(rest[i+1])
				i++
			}
		}
	}
	res, err := devCli.WaitText(kw, int(timeoutSec*1000), doTap, idx)
	if err != nil {
		return err
	}
	printJSON(res)
	return nil
}

func cmdWaitGone(devCli *device.Client, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo wait-gone <关键词> [--timeout 5.0]")
	}
	kw := rest[0]
	timeoutSec := 5.0
	for i := 1; i < len(rest); i++ {
		if rest[i] == "--timeout" && i+1 < len(rest) {
			timeoutSec, _ = strconv.ParseFloat(rest[i+1], 64)
			i++
		}
	}
	res, err := devCli.WaitGone(kw, int(timeoutSec*1000))
	if err != nil {
		return err
	}
	printJSON(res)
	return nil
}

func cmdSwipe(adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client, opts globalOpts, rest []string) error {
	if len(rest) < 4 {
		return errors.New("用法: phone-turbo swipe <x1> <y1> <x2> <y2> [--ms 180]")
	}
	x1, _ := strconv.Atoi(rest[0])
	y1, _ := strconv.Atoi(rest[1])
	x2, _ := strconv.Atoi(rest[2])
	y2, _ := strconv.Atoi(rest[3])
	dur := 180
	for i := 4; i < len(rest); i++ {
		if rest[i] == "--ms" && i+1 < len(rest) {
			dur, _ = strconv.Atoi(rest[i+1])
			i++
		}
	}
	r := &macro.Runner{ADB: adbCli, Dev: devCli, ESP: espCli, Serial: opts.Serial, DefaultEngine: opts.Engine}
	steps, err := r.Run(fmt.Sprintf("swipe %d %d %d %d %d", x1, y1, x2, y2, dur))
	if err != nil {
		return err
	}
	printJSON(steps[0])
	return nil
}

func cmdKey(adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client, opts globalOpts, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo key <home|back|enter|wake|...>")
	}
	r := &macro.Runner{ADB: adbCli, Dev: devCli, ESP: espCli, Serial: opts.Serial, DefaultEngine: opts.Engine}
	steps, err := r.Run("key " + rest[0])
	if err != nil {
		return err
	}
	printJSON(steps[0])
	return nil
}

func cmdShot(adbCli *adb.Client, devCli *device.Client, opts globalOpts, rest []string) error {
	outPath := "/tmp/phone-turbo-shot.jpg"
	maxSize := 960
	quality := 72
	for i := 0; i < len(rest); i++ {
		switch rest[i] {
		case "--out":
			if i+1 < len(rest) {
				outPath = rest[i+1]
				i++
			}
		case "--max-size":
			if i+1 < len(rest) {
				maxSize, _ = strconv.Atoi(rest[i+1])
				i++
			}
		case "--quality":
			if i+1 < len(rest) {
				quality, _ = strconv.Atoi(rest[i+1])
				i++
			}
		}
	}
	t0 := time.Now()
	_ = os.MkdirAll(filepath.Dir(outPath), 0o755)

	if opts.Engine == "esp32" {
		args := []string{"screenshot", "--format", "jpeg", "--quality", strconv.Itoa(quality), "--output", outPath}
		if maxSize > 0 {
			args = append(args, "--max-size", strconv.Itoa(maxSize))
		}
		if out, err := exec.Command("esp32agent", args...).CombinedOutput(); err != nil {
			return fmt.Errorf("esp32agent 截屏失败: %s", strings.TrimSpace(string(out)))
		}
		st, _ := os.Stat(outPath)
		printJSON(map[string]any{"ok": true, "engine": "esp32", "path": outPath, "size_kb": float64(st.Size()) / 1024.0, "elapsed_ms": time.Since(t0).Milliseconds()})
		return nil
	}

	if opts.Engine == "adb" {
		serial, err := adbCli.PickSerial(opts.Serial)
		if err != nil {
			return err
		}
		pngData, err := adbCli.ExecRaw(serial, "screencap -p", 10*time.Second)
		if err != nil || len(pngData) < 100 {
			return fmt.Errorf("ADB screencap 失败: %v", err)
		}
		tmpFile, err := os.CreateTemp("", "pt-shot-*.png")
		if err != nil {
			return err
		}
		tmpPath := tmpFile.Name()
		_, _ = tmpFile.Write(pngData)
		_ = tmpFile.Close()
		defer os.Remove(tmpPath)

		sipsArgs := []string{"-s", "format", "jpeg", "-s", "formatOptions", strconv.Itoa(quality)}
		if maxSize > 0 {
			sipsArgs = append(sipsArgs, "-Z", strconv.Itoa(maxSize))
		}
		sipsArgs = append(sipsArgs, tmpPath, "--out", outPath)
		if out, err := exec.Command("sips", sipsArgs...).CombinedOutput(); err != nil {
			return fmt.Errorf("sips 转码失败: %s", strings.TrimSpace(string(out)))
		}
		st, _ := os.Stat(outPath)
		printJSON(map[string]any{"ok": true, "engine": "adb", "path": outPath, "size_kb": float64(st.Size()) / 1024.0, "elapsed_ms": time.Since(t0).Milliseconds()})
		return nil
	}

	// 默认 L5 极速模式：手机端硬件直截 + 内存缩图 JPEG 传输（~60–100ms）
	jpg, err := devCli.Shot(maxSize, quality)
	if err != nil {
		return err
	}
	if err := os.WriteFile(outPath, jpg, 0o644); err != nil {
		return err
	}
	printJSON(map[string]any{
		"ok":         true,
		"engine":     "daemon",
		"path":       outPath,
		"size_kb":    float64(int(float64(len(jpg))/102.4)) / 10.0,
		"elapsed_ms": time.Since(t0).Milliseconds(),
	})
	return nil
}

func cmdMacro(adbCli *adb.Client, devCli *device.Client, espCli *esp32.Client, opts globalOpts, rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo macro \"open qqmail; wait-text 收件箱 3; ui\"")
	}
	t0 := time.Now()
	r := &macro.Runner{ADB: adbCli, Dev: devCli, ESP: espCli, Serial: opts.Serial, DefaultEngine: opts.Engine}
	steps, err := r.Run(strings.Join(rest, " "))
	if err != nil {
		return err
	}
	printJSONIndent(map[string]any{
		"ok":       true,
		"total_ms": time.Since(t0).Milliseconds(),
		"steps":    steps,
	})
	return nil
}

func cmdDouyin(adbCli *adb.Client, devCli *device.Client, serial string, rest []string) error {
	opt := douyin.Options{Serial: serial, MinSec: 3.0, MaxSec: 10.0}
	for i := 0; i < len(rest); i++ {
		switch rest[i] {
		case "--serial", "-s":
			if i+1 < len(rest) {
				opt.Serial = rest[i+1]
				i++
			}
		case "--min-sec":
			if i+1 < len(rest) {
				opt.MinSec, _ = strconv.ParseFloat(rest[i+1], 64)
				i++
			}
		case "--max-sec":
			if i+1 < len(rest) {
				opt.MaxSec, _ = strconv.ParseFloat(rest[i+1], 64)
				i++
			}
		case "--duration-sec":
			if i+1 < len(rest) {
				opt.DurationSec, _ = strconv.ParseFloat(rest[i+1], 64)
				i++
			}
		case "--max-count":
			if i+1 < len(rest) {
				opt.MaxCount, _ = strconv.Atoi(rest[i+1])
				i++
			}
		case "--json":
			opt.JSONSummary = true
		case "--no-verify":
			opt.NoVerify = true
		}
	}
	_, err := douyin.Run(adbCli, devCli, opt)
	return err
}

func printJSON(v any) {
	b, _ := json.Marshal(v)
	fmt.Println(string(b))
}

func printJSONIndent(v any) {
	b, _ := json.MarshalIndent(v, "", "  ")
	fmt.Println(string(b))
}

func printUsage() {
	fmt.Printf(`phone-turbo %s — L5 全栈极速安卓操控引擎（常驻 DEX 内核 + Go 原生 ADB 协议 + ESP32-S3 物理层）

全局选项：
  -s, --serial <id>     指定 ADB 真机序列号（默认自动跳过模拟器并优先无线真机）
  --daemon (默认)       走手机端常驻 L5 内核（~10ms 级定位/点击，~60ms 硬件截屏，零冷启动）
  --adb                 回退原生 ADB Server 协议直连
  --esp32               动作走 ESP32-S3 物理蓝牙绝对坐标触控笔（硬件防风控）

核心命令：
  status                并发检查 ADB 真机、L5 常驻内核与 ESP32 通道状态（<380ms）
  reconnect             亚秒级自动扫描当前 Wi-Fi 网段 5555 端口重连无线 ADB 并预热 L5
  wifi-adb              将 USB 真机一键切换为无线 ADB（5555 端口）
  pair-wireless         Android 11+ 无线调试配对并连接
  server <op>           管理手机端常驻内核：start / stop / restart / status
  apps [--refresh]      查看或刷新手机全部可启动应用包名与主 Activity 本地缓存
  open <app> [--nowait] 命中本地缓存极速直启任意 App（支持 40+ 中文别名）
  info / current        毫秒级查询分辨率、亮屏状态与当前前台包名
  ui [--filter kw]      可见子树剪枝抓取当前屏幕控件树（支持 --json / --all-windows）
  find <kw>             5ms 级系统原生关键词定位控件坐标
  tap <x> <y> [--hold ms] [--count 2] 点击像素坐标（--hold 600 长按；--count 2 双击）
  tap-text <kw>         原生极速文字定位并点击（支持 --index N / --hold ms / --optional）
  tap-id <res-id>       按 Android resource-id 定位并点击/长按（--index / --hold ms）
  wait-text <kw>        手机本地高频轮询等待文字出现（支持 --timeout 5 --tap）
  wait-gone <kw>        等待加载框或开屏广告消失（支持 --timeout 5）
  wait-stable           等待界面稳定（--timeout 3 --quiet-ms 350）
  dismiss [更多文案]    自动尝试关闭常见弹窗/广告/权限提示
  swipe x1 y1 x2 y2     拟人缓动曲线滑动（支持 --ms 180）
  swipe-dir <dir>       方向滑动 up/down/left/right（--scale 0.5 / --ms 300）
  scroll-to <kw>        自动滚动查找文字控件（--max 8 / --tap）
  url <url>             用系统默认应用打开 URL / deep link
  logcat                拉取设备日志（--lines N / --filter kw / --clear）
  shell <cmd>           直接执行设备 shell 命令（输出截断 64KB）
  app-stop <pkg>        强制停止应用（am force-stop）
  app-clear <pkg>       清除应用数据（pm clear）
  app-install <apk>     安装/覆盖安装本地 APK（adb install -r）
  app-uninstall <pkg>   卸载应用（pm uninstall）
  record-screen         设备录屏并回传 MP4（--seconds 5 / --out /tmp/phone-screen.mp4 / --bit-rate）
  key <name>            发送按键：home / back / enter / wake / recent / vol_up / ...
  text <内容>           输入文本（支持 ASCII 直注与中文无障碍/剪贴板输入）
  shot                  GPU 直截 + 手机端内存缩图 JPEG（支持 --out / --max-size / --quality）
  macro "<script>"      单长连接连发多步宏（支持 open/wait-text/wait-tap/tap-text-if/scroll-to/swipe-dir/url/ui/shot/...）
  douyin                自适应分辨率 + 自动重连的抖音纯浏览随机翻页守护引擎
  omni <subcmd>         控制 ESP32-Omni 全硬件工作台（status/selftest/oled/led/speak/tone/record/lamp/set-host）
  mcp                   启动标准 MCP Server（JSON-RPC 2.0 over stdio，常驻长连接供 AI 调用）
`, Version)
}
