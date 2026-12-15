package main

import (
	"errors"
	"fmt"
	"strconv"
	"strings"

	"phone-turbo/internal/omni"
)

func cmdOmni(rest []string) error {
	if len(rest) == 0 {
		return errors.New("用法: phone-turbo omni [--host IP] <status|selftest|set-host|oled|emotions|led|tone|speak|stop-audio|volume|mic|record|ptt-wav|loopback|wifi|ota|time|reboot|lamp|events|hid>")
	}
	host := ""
	idx := 0
	for idx < len(rest) {
		if rest[idx] == "--host" && idx+1 < len(rest) {
			host = rest[idx+1]
			idx += 2
			continue
		}
		break
	}
	if idx >= len(rest) {
		return errors.New("缺少 omni 子命令")
	}
	sub := strings.ToLower(rest[idx])
	args := rest[idx+1:]
	oc := omni.NewClient(host)
	if host != "" {
		oc.SaveHost(host)
	}

	var (
		res map[string]any
		err error
	)
	switch sub {
	case "set-host":
		if len(args) == 0 {
			return errors.New("用法: phone-turbo omni set-host <IP或域名>")
		}
		oc.SaveHost(args[0])
		printJSON(map[string]any{"ok": true, "host": oc.Host})
		return nil
	case "status":
		res, err = oc.Status()
	case "selftest":
		res, err = oc.SelfTest()
	case "oled":
		params := map[string]string{}
		for i := 0; i < len(args); i++ {
			if strings.HasPrefix(args[i], "--") && i+1 < len(args) {
				params[strings.TrimPrefix(args[i], "--")] = args[i+1]
				i++
			}
		}
		res, err = oc.Oled(params)
	case "led":
		mode := "breathe"
		r, g, b, bri, spd := -1, -1, -1, -1, -1
		for i := 0; i < len(args); i++ {
			switch args[i] {
			case "--mode":
				if i+1 < len(args) { mode = args[i+1]; i++ }
			case "--r":
				if i+1 < len(args) { r, _ = strconv.Atoi(args[i+1]); i++ }
			case "--g":
				if i+1 < len(args) { g, _ = strconv.Atoi(args[i+1]); i++ }
			case "--b":
				if i+1 < len(args) { b, _ = strconv.Atoi(args[i+1]); i++ }
			case "--brightness":
				if i+1 < len(args) { bri, _ = strconv.Atoi(args[i+1]); i++ }
			case "--speed-ms":
				if i+1 < len(args) { spd, _ = strconv.Atoi(args[i+1]); i++ }
			default:
				if !strings.HasPrefix(args[i], "--") { mode = args[i] }
			}
		}
		res, err = oc.Led(mode, r, g, b, bri, spd)
	case "tone":
		preset := ""
		freq, ms := 880, 150
		for i := 0; i < len(args); i++ {
			switch args[i] {
			case "--preset":
				if i+1 < len(args) { preset = args[i+1]; i++ }
			case "--freq":
				if i+1 < len(args) { freq, _ = strconv.Atoi(args[i+1]); i++ }
			case "--ms":
				if i+1 < len(args) { ms, _ = strconv.Atoi(args[i+1]); i++ }
			default:
				if !strings.HasPrefix(args[i], "--") && preset == "" { preset = args[i] }
			}
		}
		res, err = oc.Tone(preset, freq, ms)
	case "volume":
		vol := -1
		mode := ""
		for i := 0; i < len(args); i++ {
			if args[i] == "--mode" && i+1 < len(args) {
				mode = args[i+1]
				i++
			} else if v, e := strconv.Atoi(args[i]); e == nil {
				vol = v
			}
		}
		res, err = oc.SetAudio(vol, mode)
	case "speak":
		if len(args) == 0 {
			return errors.New("用法: phone-turbo omni speak <要播报的中英文内容> [--voice Tingting]")
		}
		voice := ""
		var parts []string
		for i := 0; i < len(args); i++ {
			if args[i] == "--voice" && i+1 < len(args) {
				voice = args[i+1]
				i++
			} else {
				parts = append(parts, args[i])
			}
		}
		res, err = oc.Speak(strings.Join(parts, " "), voice)
	case "emotions":
		res, err = oc.Emotions()
	case "stop-audio":
		res, err = oc.StopAudio()
	case "mic":
		res, err = oc.Mic()
	case "record":
		sec := 4.0
		outPath := "/tmp/esp32-omni-rec.wav"
		autoStop := false
		silenceMs := 900
		for i := 0; i < len(args); i++ {
			switch args[i] {
			case "--sec":
				if i+1 < len(args) { sec, _ = strconv.ParseFloat(args[i+1], 64); i++ }
			case "--out":
				if i+1 < len(args) { outPath = args[i+1]; i++ }
			case "--auto-stop":
				autoStop = true
			case "--silence-ms":
				if i+1 < len(args) { silenceMs, _ = strconv.Atoi(args[i+1]); i++ }
			}
		}
		res, err = oc.RecordWavAuto(sec, outPath, autoStop, silenceMs)
	case "ptt-wav":
		outPath := "/tmp/esp32-omni-ptt.wav"
		for i := 0; i < len(args); i++ {
			if args[i] == "--out" && i+1 < len(args) { outPath = args[i+1]; i++ }
		}
		res, err = oc.DownloadPttWav(outPath)
	case "loopback":
		sec := 3.0
		for i := 0; i < len(args); i++ {
			if args[i] == "--sec" && i+1 < len(args) { sec, _ = strconv.ParseFloat(args[i+1], 64); i++ }
		}
		res, err = oc.Loopback(sec)
	case "wifi":
		params := map[string]string{}
		if len(args) > 0 && !strings.HasPrefix(args[0], "--") {
			params["action"] = args[0]
			args = args[1:]
		}
		for i := 0; i < len(args); i++ {
			if strings.HasPrefix(args[i], "--") && i+1 < len(args) {
				params[strings.TrimPrefix(args[i], "--")] = args[i+1]
				i++
			}
		}
		res, err = oc.Wifi(params)
	case "ota":
		if len(args) == 0 {
			return errors.New("用法: phone-turbo omni ota <firmware.ino.bin>")
		}
		res, err = oc.OtaUpload(args[0])
	case "time":
		res, err = oc.Time()
	case "reboot":
		res, err = oc.Reboot()
	case "lamp":
		on := true
		duty := -1
		for i := 0; i < len(args); i++ {
			switch args[i] {
			case "off", "0", "false":
				on = false
			case "on", "1", "true":
				on = true
			case "--duty":
				if i+1 < len(args) { duty, _ = strconv.Atoi(args[i+1]); i++ }
			}
		}
		res, err = oc.Lamp(on, duty)
	case "events":
		clr := len(args) > 0 && (args[0] == "--clear" || args[0] == "clear")
		res, err = oc.Events(clr)
	case "hid":
		params := map[string]string{}
		for i := 0; i < len(args); i++ {
			if strings.HasPrefix(args[i], "--") && i+1 < len(args) {
				params[strings.TrimPrefix(args[i], "--")] = args[i+1]
				i++
			}
		}
		res, err = oc.Hid(params)
	default:
		return fmt.Errorf("未知 omni 子命令: %s", sub)
	}
	if err != nil {
		return err
	}
	printJSONIndent(res)
	return nil
}
