package douyin

import (
	"context"
	"encoding/json"
	"fmt"
	"math"
	"math/rand"
	"os"
	"os/signal"
	"syscall"
	"time"

	"phone-turbo/internal/adb"
	"phone-turbo/internal/device"
)

// Options 定义抖音纯浏览自动翻页运行参数（仅上滑，严禁点赞/评论/关注）。
type Options struct {
	Serial      string
	MinSec      float64
	MaxSec      float64
	DurationSec float64
	MaxCount    int
	JSONSummary bool
}

// Summary 汇总一次抖音刷屏运行的完整指标。
type Summary struct {
	OK        bool    `json:"ok"`
	Count     int     `json:"count"`
	ElapsedS  float64 `json:"elapsed_s"`
	StayMinS  float64 `json:"stay_min_s"`
	StayMaxS  float64 `json:"stay_max_s"`
	StayAvgS  float64 `json:"stay_avg_s"`
	SwipeMin  int64   `json:"swipe_min_ms"`
	SwipeMax  int64   `json:"swipe_max_ms"`
	Width     int     `json:"width"`
	Height    int     `json:"height"`
	Serial    string  `json:"serial"`
}

// Run 启动抖音自适应极速随机翻页循环（长连接零冷启动、断线自动重连、分辨率自适应）。
func Run(adbCli *adb.Client, devCli *device.Client, opt Options) (*Summary, error) {
	if opt.MinSec <= 0 {
		opt.MinSec = 3.0
	}
	if opt.MaxSec < opt.MinSec {
		opt.MaxSec = opt.MinSec
	}

	// 1. 定位真机（若失联自动尝试 reconnect 一次）
	serial, err := adbCli.PickSerial(opt.Serial)
	if err != nil {
		rec, rerr := adbCli.Reconnect()
		if rerr != nil || !rec.OK || len(rec.RealDevices) == 0 {
			return nil, fmt.Errorf("未找到在线安卓真机且自动重连失败: %w", err)
		}
		serial = rec.RealDevices[0].Serial
	}

	// 2. 启动常驻内核并获取真实屏幕分辨率与亮屏状态
	if err := devCli.EnsureReady(false); err != nil {
		return nil, fmt.Errorf("启动手机常驻内核失败: %w", err)
	}
	info, err := devCli.Info()
	if err != nil {
		return nil, err
	}
	if !info.Awake {
		return nil, fmt.Errorf("手机当前处于息屏状态，请先解锁并保持亮屏后再启动刷抖音")
	}
	w, h := info.Width, info.Height
	if w <= 0 || h <= 0 {
		w, h = 1216, 2640
	}

	// 3. 确保抖音处于前台（走缓存瞬开）
	if _, err := adbCli.OpenApp(serial, "抖音", false); err != nil {
		return nil, fmt.Errorf("启动抖音失败: %w", err)
	}

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	rng := rand.New(rand.NewSource(time.Now().UnixNano()))
	start := time.Now()
	var deadline time.Time
	if opt.DurationSec > 0 {
		deadline = start.Add(time.Duration(opt.DurationSec * float64(time.Second)))
	}

	durHint := ""
	if opt.DurationSec > 0 {
		durHint = fmt.Sprintf("，定时 %.0f 秒", opt.DurationSec)
	}
	if opt.MaxCount > 0 {
		durHint += fmt.Sprintf("，上限 %d 条", opt.MaxCount)
	}
	fmt.Printf("[OK] L5 极速引擎已启动抖音 (%s, %dx%d)：每条随机停留 %.1f–%.1f 秒%s（纯浏览无互动）\n",
		serial, w, h, opt.MinSec, opt.MaxSec, durHint)

	var (
		count      int
		failStreak int
		staySum    float64
		stayMin    = math.MaxFloat64
		stayMax    = 0.0
		swMin      = int64(math.MaxInt64)
		swMax      = int64(0)
	)

	for {
		if ctx.Err() != nil {
			break
		}
		if !deadline.IsZero() && !time.Now().Before(deadline) {
			break
		}
		if opt.MaxCount > 0 && count >= opt.MaxCount {
			break
		}

		stay := opt.MinSec + rng.Float64()*(opt.MaxSec-opt.MinSec)
		waitDur := time.Duration(stay * float64(time.Second))
		if !deadline.IsZero() {
			rem := time.Until(deadline)
			if rem <= 0 {
				break
			}
			if waitDur > rem {
				waitDur = rem
			}
		}

		timer := time.NewTimer(waitDur)
		select {
		case <-ctx.Done():
			timer.Stop()
			goto done
		case <-timer.C:
		}
		if !deadline.IsZero() && !time.Now().Before(deadline) {
			break
		}

		// 按实际屏幕分辨率自适应生成自然拟人滑动起止坐标
		x1 := int(float64(w) * (0.43 + rng.Float64()*0.14))
		x2 := x1 + rng.Intn(71) - 35
		y1 := int(float64(h) * (0.70 + rng.Float64()*0.08))
		y2 := int(float64(h) * (0.18 + rng.Float64()*0.07))
		durMs := 140 + rng.Intn(95)

		t0 := time.Now()
		_, err := devCli.Swipe(x1, y1, x2, y2, durMs, true)
		rpcMs := time.Since(t0).Milliseconds()
		if err != nil {
			failStreak++
			fmt.Printf("[WARN] 滑动失败 (%d/3): %v\n", failStreak, err)
			if failStreak >= 3 {
				fmt.Println("[ERR] 连续 3 次通信失败，自动退出。")
				break
			}
			// 尝试自愈重连
			_, _ = adbCli.Reconnect()
			_ = devCli.EnsureReady(false)
			continue
		}

		failStreak = 0
		count++
		staySum += stay
		if stay < stayMin {
			stayMin = stay
		}
		if stay > stayMax {
			stayMax = stay
		}
		if rpcMs < swMin {
			swMin = rpcMs
		}
		if rpcMs > swMax {
			swMax = rpcMs
		}
		fmt.Printf("[%s] #%d 停留 %.1fs -> swipe (%d,%d)->(%d,%d) %dms (总耗时 %dms)\n",
			time.Now().Format("15:04:05"), count, stay, x1, y1, x2, y2, durMs, rpcMs)
	}

done:
	elapsed := time.Since(start).Seconds()
	sum := &Summary{
		OK:       true,
		Count:    count,
		ElapsedS: math.Round(elapsed*10) / 10,
		Width:    w,
		Height:   h,
		Serial:   serial,
	}
	if count > 0 {
		sum.StayMinS = math.Round(stayMin*10) / 10
		sum.StayMaxS = math.Round(stayMax*10) / 10
		sum.StayAvgS = math.Round((staySum/float64(count))*10) / 10
		sum.SwipeMin = swMin
		sum.SwipeMax = swMax
	}
	if opt.JSONSummary {
		b, _ := json.Marshal(sum)
		fmt.Println(string(b))
	} else if count > 0 {
		fmt.Printf("[SUMMARY] count=%d elapsed_s=%.1f stay_min=%.1fs stay_max=%.1fs stay_avg=%.1fs swipe_min=%dms swipe_max=%dms\n",
			sum.Count, sum.ElapsedS, sum.StayMinS, sum.StayMaxS, sum.StayAvgS, sum.SwipeMin, sum.SwipeMax)
	} else {
		fmt.Printf("[SUMMARY] count=0 elapsed_s=%.1f\n", sum.ElapsedS)
	}
	return sum, nil
}
