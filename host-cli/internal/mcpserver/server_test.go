package mcpserver

import (
	"bytes"
	"encoding/json"
	"strings"
	"testing"
)

func TestMCPHandshakeAndToolsList(t *testing.T) {
	srv := New("2.0.0-L5-test", nil, nil, nil, "")

	input := strings.Join([]string{
		`{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}}`,
		`{"jsonrpc":"2.0","method":"notifications/initialized"}`,
		`{"jsonrpc":"2.0","id":2,"method":"ping"}`,
		`{"jsonrpc":"2.0","id":3,"method":"tools/list"}`,
		`{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"nonexistent_tool","arguments":{}}}`,
		`{"jsonrpc":"2.0","id":5,"method":"unknown/method"}`,
		`{invalid-json`,
	}, "\n") + "\n"

	var out bytes.Buffer
	if err := srv.ServeStdio(strings.NewReader(input), &out); err != nil {
		t.Fatalf("ServeStdio error: %v", err)
	}

	lines := strings.Split(strings.TrimSpace(out.String()), "\n")
	// notification 不回包，应正好返回 6 条响应
	if len(lines) != 6 {
		t.Fatalf("expected 6 responses, got %d:\n%s", len(lines), out.String())
	}

	// 1. initialize
	var r1 rpcMsg
	if err := json.Unmarshal([]byte(lines[0]), &r1); err != nil || r1.Error != nil {
		t.Fatalf("initialize failed: %s", lines[0])
	}
	if !strings.Contains(string(r1.Result), `"name":"phone-turbo"`) {
		t.Fatalf("initialize missing serverInfo: %s", string(r1.Result))
	}

	// 2. ping
	var r2 rpcMsg
	if err := json.Unmarshal([]byte(lines[1]), &r2); err != nil || r2.Error != nil {
		t.Fatalf("ping failed: %s", lines[1])
	}

	// 3. tools/list
	var r3 struct {
		Result struct {
			Tools []toolDef `json:"tools"`
		} `json:"result"`
	}
	if err := json.Unmarshal([]byte(lines[2]), &r3); err != nil {
		t.Fatalf("tools/list parse failed: %v", err)
	}
	if len(r3.Result.Tools) != 23 {
		t.Fatalf("expected 23 tools (15 phone + 8 esp32_omni), got %d", len(r3.Result.Tools))
	}

	// 4. unknown tool -> isError=true
	if !strings.Contains(lines[3], `"isError":true`) {
		t.Fatalf("expected isError=true for unknown tool: %s", lines[3])
	}

	// 5. method not found -> -32601
	if !strings.Contains(lines[4], `-32601`) {
		t.Fatalf("expected -32601 for unknown method: %s", lines[4])
	}

	// 6. parse error -> -32700
	if !strings.Contains(lines[5], `-32700`) {
		t.Fatalf("expected -32700 for invalid json: %s", lines[5])
	}
}
