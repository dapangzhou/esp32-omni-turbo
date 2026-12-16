package device

import (
	"encoding/binary"
	"encoding/json"
	"net"
	"strings"
	"testing"
)

func TestTryQuickInfo(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()

	go func() {
		conn, err := ln.Accept()
		if err != nil {
			return
		}
		defer conn.Close()
		buf := make([]byte, 64)
		n, _ := conn.Read(buf)
		if !strings.HasPrefix(string(buf[:n]), "INFO") {
			return
		}
		payload, _ := json.Marshal(InfoResp{OK: true, Version: ExpectedVersion, Width: 1216, Height: 2640, Awake: true})
		frame := make([]byte, 8)
		copy(frame[:4], "JSON")
		binary.BigEndian.PutUint32(frame[4:], uint32(len(payload)))
		_, _ = conn.Write(append(frame, payload...))
	}()

	port := ln.Addr().(*net.TCPAddr).Port
	c := NewClient(nil, "", port)
	defer c.Close()
	info, ok := c.TryQuickInfo()
	if !ok {
		t.Fatal("TryQuickInfo should succeed on a live framed INFO response")
	}
	if info.Width != 1216 || info.Height != 2640 || !info.Awake {
		t.Fatalf("unexpected info: %+v", info)
	}
}

func TestUILabelsSignature(t *testing.T) {
	a := uiLabelsSignature(&NodesResp{Nodes: []Node{{Label: "@作者"}, {Label: "评论6"}, {Label: "123"}}})
	b := uiLabelsSignature(&NodesResp{Nodes: []Node{{Label: "评论6"}, {Label: "@作者"}, {Label: "456"}}})
	if a == "" || a != b {
		t.Fatalf("signature should ignore order and pure numbers: %q vs %q", a, b)
	}
	if c := uiLabelsSignature(&NodesResp{Nodes: []Node{{Label: "@作者B"}}}); c == a {
		t.Fatal("different content must produce different signature")
	}
}
