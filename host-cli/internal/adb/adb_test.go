package adb

import "testing"

func TestMatchInCache(t *testing.T) {
	acts := map[string]string{
		"com.tencent.mm":             "com.tencent.mm/.ui.LauncherUI",
		"com.tencent.androidqqmail":  "com.tencent.androidqqmail/com.tencent.qqmail.launcher.desktop.LauncherActivity",
		"cn.soulapp.android":         "cn.soulapp.android/.ui.SplashActivity",
		"com.ss.android.ugc.aweme":   "com.ss.android.ugc.aweme/.splash.SplashActivity",
		"com.vivo.weather":           "com.vivo.weather/.WeatherMain",
	}

	cases := []struct {
		query string
		want  string
	}{
		{"微信", acts["com.tencent.mm"]},
		{"qq邮箱", acts["com.tencent.androidqqmail"]},
		{"Soul", acts["cn.soulapp.android"]},
		{"抖音", acts["com.ss.android.ugc.aweme"]},
		{"天气", acts["com.vivo.weather"]},
		{"com.vivo.weather", acts["com.vivo.weather"]},
		{"aweme", acts["com.ss.android.ugc.aweme"]},
	}
	for _, tc := range cases {
		got, ok := matchInCache(tc.query, acts)
		if !ok || got != tc.want {
			t.Errorf("matchInCache(%q) = (%q, %v), want (%q, true)", tc.query, got, ok, tc.want)
		}
	}
}
