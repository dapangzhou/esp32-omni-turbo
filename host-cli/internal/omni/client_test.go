package omni

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

func TestExtractWavPCM(t *testing.T) {
	// 构造带 FLLR 扩展块的 WAV（模拟 macOS afconvert 输出格式）
	wav := make([]byte, 0, 64)
	wav = append(wav, []byte("RIFF")...)
	wav = append(wav, 0, 0, 0, 0)
	wav = append(wav, []byte("WAVE")...)
	// fmt chunk (16 bytes)
	wav = append(wav, []byte("fmt ")...)
	wav = append(wav, 16, 0, 0, 0)
	wav = append(wav, make([]byte, 16)...)
	// FLLR chunk (4 bytes)
	wav = append(wav, []byte("FLLR")...)
	wav = append(wav, 4, 0, 0, 0, 1, 2, 3, 4)
	// data chunk (6 bytes)
	wav = append(wav, []byte("data")...)
	wav = append(wav, 6, 0, 0, 0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66)

	pcm := extractWavPCM(wav)
	if len(pcm) != 6 || pcm[0] != 0x11 || pcm[5] != 0x66 {
		t.Fatalf("extractWavPCM failed: got %x", pcm)
	}
}

func TestHidTimeout(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		time.Sleep(300 * time.Millisecond)
		_, _ = w.Write([]byte(`{"ok":true}`))
	}))
	defer srv.Close()

	c := NewClient(strings.TrimPrefix(srv.URL, "http://"))
	t0 := time.Now()
	if _, err := c.HidTimeout(map[string]string{"action": "status"}, 80*time.Millisecond); err == nil {
		t.Fatal("expected timeout error when ESP32 responds slower than the request timeout")
	}
	if elapsed := time.Since(t0); elapsed > 250*time.Millisecond {
		t.Fatalf("request timeout not enforced: elapsed=%v", elapsed)
	}
}
