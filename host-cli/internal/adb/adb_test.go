package adb

import "testing"

func TestMatchInCache(t *testing.T) {
	acts := map[string]string{
		"com.tencent.mm":            "com.tencent.mm/.ui.LauncherUI",
		"com.tencent.androidqqmail": "com.tencent.androidqqmail/com.tencent.qqmail.launcher.desktop.LauncherActivity",
		"cn.soulapp.android":        "cn.soulapp.android/.ui.SplashActivity",
		"com.ss.android.ugc.aweme":  "com.ss.android.ugc.aweme/.splash.SplashActivity",
		"com.vivo.weather":          "com.vivo.weather/.WeatherMain",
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

func TestOpenURLValidationAndQuote(t *testing.T) {
	for _, bad := range []string{"javascript:alert(1)", "file:///etc/passwd", "content://x", "intent:#Intent;end", "no-scheme-url"} {
		if err := validateOpenURL(bad); err == nil {
			t.Fatalf("should reject %q", bad)
		}
	}
	for _, ok := range []string{"https://example.com/a?x=1&y=2", "weixin://", "mailto:a@b.com", "bilibili://video/123"} {
		if err := validateOpenURL(ok); err != nil {
			t.Fatalf("should accept %q: %v", ok, err)
		}
	}
	if got := shellSingleQuote("https://a.com/?x=1&y=2"); got != "'https://a.com/?x=1&y=2'" {
		t.Fatalf("unexpected quote: %s", got)
	}
	if got := shellSingleQuote("a'b"); got != `'a'\''b'` {
		t.Fatalf("single quote escaping wrong: %s", got)
	}
}

func TestValidatePackageName(t *testing.T) {
	for _, ok := range []string{"com.tencent.mm", "cn.soulapp.android", "ai.manina.agent.debug"} {
		if err := validatePackageName(ok); err != nil {
			t.Fatalf("should accept %s: %v", ok, err)
		}
	}
	for _, bad := range []string{"", "com", "a; rm -rf /", "com.foo bar", "../x", "com.foo;id"} {
		if err := validatePackageName(bad); err == nil {
			t.Fatalf("should reject %q", bad)
		}
	}
}
