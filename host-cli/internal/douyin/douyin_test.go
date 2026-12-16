package douyin

import "testing"

func TestSignatureFromLabels(t *testing.T) {
	a, ok := signatureFromLabels([]string{"@作者A", "评论6，按钮", "123"})
	if !ok {
		t.Fatal("signature should be valid for non-numeric labels")
	}
	b, _ := signatureFromLabels([]string{"评论6，按钮", "@作者A", "456"})
	if a != b {
		t.Fatal("signature should ignore label order and pure numbers")
	}
	c, _ := signatureFromLabels([]string{"@作者B", "评论6，按钮"})
	if a == c {
		t.Fatal("different page content should produce different signature")
	}
	if _, ok := signatureFromLabels([]string{"123", "456", ""}); ok {
		t.Fatal("pure numeric / empty labels should yield invalid signature")
	}
}
