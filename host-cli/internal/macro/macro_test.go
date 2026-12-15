package macro

import (
	"reflect"
	"testing"
)

func TestSplitStepsAndTokens(t *testing.T) {
	script := `open "qq邮箱"; wait-text '收件箱' 3.0; tap-text-if 跳过 --esp32; text "你好; 世界"; ui`
	steps := splitSteps(script)
	wantSteps := []string{
		`open "qq邮箱"`,
		`wait-text '收件箱' 3.0`,
		`tap-text-if 跳过 --esp32`,
		`text "你好; 世界"`,
		`ui`,
	}
	if !reflect.DeepEqual(steps, wantSteps) {
		t.Fatalf("splitSteps mismatch:\ngot:  %#v\nwant: %#v", steps, wantSteps)
	}

	toks, err := splitShellTokens(`text "你好; 世界"`)
	if err != nil {
		t.Fatalf("splitShellTokens err: %v", err)
	}
	wantToks := []string{"text", "你好; 世界"}
	if !reflect.DeepEqual(toks, wantToks) {
		t.Fatalf("splitShellTokens mismatch: got=%#v want=%#v", toks, wantToks)
	}
}
