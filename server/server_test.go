package main

import (
	"bufio"
	"encoding/json"
	"net"
	"strings"
	"testing"
	"time"
)

type tc struct {
	t  *testing.T
	nc net.Conn
	r  *bufio.Reader
}

func dial(t *testing.T, addr, name string) *tc {
	nc, err := net.Dial("tcp", addr)
	if err != nil {
		t.Fatal(err)
	}
	c := &tc{t, nc, bufio.NewReader(nc)}
	c.send(map[string]any{"t": "hello", "name": name})
	if m := c.want("welcome"); m["name"] == "" {
		t.Fatal("no name")
	}
	return c
}

func (c *tc) send(v any) {
	b, _ := json.Marshal(v)
	c.nc.Write(append(b, '\n'))
}

// reads until a message of type typ arrives (skipping others), with a timeout
func (c *tc) want(typ string) map[string]any {
	c.nc.SetReadDeadline(time.Now().Add(3 * time.Second))
	for {
		line, err := c.r.ReadString('\n')
		if err != nil {
			c.t.Fatalf("waiting for %q: %v", typ, err)
		}
		var m map[string]any
		json.Unmarshal([]byte(line), &m)
		if m["t"] == typ {
			return m
		}
	}
}

// waitReady blocks until a room update shows somebody ready (the guest's "ready" travels on another connection,
// so the host's "start" could otherwise overtake it).
func (c *tc) waitReady() {
	for {
		for _, p := range c.want("room")["room"].(map[string]any)["players"].([]any) {
			if p.(map[string]any)["ready"] == true {
				return
			}
		}
	}
}

func start(t *testing.T) string {
	s := NewServer("")
	go s.ticker()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	go func() {
		for {
			nc, err := ln.Accept()
			if err != nil {
				return
			}
			go s.serve(nc)
		}
	}()
	t.Cleanup(func() { ln.Close() })
	return ln.Addr().String()
}

const md5a = "f7feeef70723184c83146f8628185e45"

func TestLeaderboard(t *testing.T) {
	a := start(t)
	c := dial(t, a, "ann")
	score := func(n int64, mods int) map[string]any {
		return map[string]any{"t": "submit", "md5": md5a, "s": map[string]any{"score": n, "acc": 0.98, "combo": 100, "mods": mods}}
	}
	c.send(score(5000, 16)) // autoplay: rejected
	c.want("error")
	c.send(map[string]any{"t": "submit", "md5": "nothex", "s": map[string]any{"score": 5, "acc": 1}})
	c.want("error")
	c.send(score(5000, 0))
	if m := c.want("submitted"); m["place"].(float64) != 1 {
		t.Fatal(m)
	}
	b := dial(t, a, "bob")
	b.send(score(9000, 0))
	if m := b.want("submitted"); m["place"].(float64) != 1 {
		t.Fatal(m)
	}
	c.send(score(4000, 0)) // worse than own best: not a new best
	if m := c.want("submitted"); m["best"] != false || m["place"].(float64) != 2 {
		t.Fatal(m)
	}
	c.send(map[string]any{"t": "top", "md5": md5a, "n": 5})
	m := c.want("top")
	sc := m["scores"].([]any)
	if len(sc) != 2 || sc[0].(map[string]any)["name"] != "bob" || sc[1].(map[string]any)["score"].(float64) != 5000 {
		t.Fatal(m)
	}
}

func TestNamesUnique(t *testing.T) {
	a := start(t)
	dial(t, a, "same")
	c := dial(t, a, "same")
	_ = c
	n := dial(t, a, "  \x1b[31mx\x00  ")
	n.send(map[string]any{"t": "rooms"})
	n.want("rooms")
}

func TestRoomFlow(t *testing.T) {
	a := start(t)
	h := dial(t, a, "host")
	g := dial(t, a, "guest")
	h.send(map[string]any{"t": "create", "name": "fun", "max": 4})
	j := h.want("joined")
	rid := int(j["room"].(map[string]any)["id"].(float64))
	g.send(map[string]any{"t": "rooms"})
	if rs := g.want("rooms")["rooms"].([]any); len(rs) != 1 {
		t.Fatal(rs)
	}
	g.send(map[string]any{"t": "join", "id": rid})
	g.want("joined")
	// guest can't set the map; host can
	g.send(map[string]any{"t": "setmap", "map": map[string]any{"md5": md5a, "title": "t", "artist": "a", "ver": "v", "len": 5}})
	h.send(map[string]any{"t": "start"}) // no map yet
	h.want("error")
	h.send(map[string]any{"t": "setmap", "map": map[string]any{"md5": md5a, "title": "T", "artist": "A", "ver": "V", "len": 5, "stars": 2.5}})
	r := h.want("room")["room"].(map[string]any)
	for r["map"] == nil {
		r = h.want("room")["room"].(map[string]any)
	}
	h.send(map[string]any{"t": "start"}) // guest not ready
	h.want("error")
	tr := true
	g.send(map[string]any{"t": "ready", "ready": tr})
	h.waitReady()
	h.send(map[string]any{"t": "start"})
	goH, goG := h.want("go"), g.want("go")
	if goH["at"].(float64) != goG["at"].(float64) || goH["at"].(float64) <= float64(time.Now().UnixMilli()) {
		t.Fatal("go times", goH, goG)
	}
	g.send(map[string]any{"t": "prog", "s": map[string]any{"score": 1234, "acc": 0.9, "combo": 12}})
	h.send(map[string]any{"t": "prog", "s": map[string]any{"score": 99999, "acc": 1.0, "combo": 30}})
	b := h.want("board")
	if ps := b["players"].([]any); len(ps) != 2 {
		t.Fatal(b)
	}
	h.send(map[string]any{"t": "fin", "s": map[string]any{"score": 99999, "acc": 1.0, "combo": 30, "rank": "SS"}})
	g.send(map[string]any{"t": "fin", "s": map[string]any{"score": 5000, "acc": 0.9, "combo": 12, "rank": "A"}})
	res := g.want("results")["players"].([]any)
	if res[0].(map[string]any)["name"] != "host" || res[1].(map[string]any)["s"].(map[string]any)["score"].(float64) != 5000 {
		t.Fatal(res)
	}
	// back to lobby; host leaves -> guest becomes host
	h.send(map[string]any{"t": "leave"})
	r2 := g.want("room")["room"].(map[string]any)
	for len(r2["players"].([]any)) != 1 {
		r2 = g.want("room")["room"].(map[string]any)
	}
	if r2["host"] != "guest" {
		t.Fatal(r2)
	}
	// disconnect of last player removes the room
	g.nc.Close()
	time.Sleep(200 * time.Millisecond)
	x := dial(t, a, "x")
	x.send(map[string]any{"t": "rooms"})
	if rs := x.want("rooms")["rooms"].([]any); len(rs) != 0 {
		t.Fatal("room should be gone", rs)
	}
}

func TestDisconnectWhilePlayingFinishes(t *testing.T) {
	a := start(t)
	h := dial(t, a, "h")
	g := dial(t, a, "g")
	h.send(map[string]any{"t": "create"})
	rid := int(h.want("joined")["room"].(map[string]any)["id"].(float64))
	g.send(map[string]any{"t": "join", "id": rid})
	g.want("joined")
	h.send(map[string]any{"t": "setmap", "map": map[string]any{"md5": md5a, "title": "T", "artist": "A", "ver": "V"}})
	for h.want("room")["room"].(map[string]any)["map"] == nil { // setmap resets ready flags, so let it land first
	}
	g.send(map[string]any{"t": "ready", "ready": true})
	h.waitReady()
	h.send(map[string]any{"t": "start"})
	h.want("go")
	g.nc.Close() // guest vanishes mid-play
	h.send(map[string]any{"t": "fin", "s": map[string]any{"score": 10, "acc": 1}})
	res := h.want("results")["players"].([]any)
	if len(res) != 1 || !strings.Contains(res[0].(map[string]any)["name"].(string), "h") {
		t.Fatal(res)
	}
}

func TestGarbageIsIgnored(t *testing.T) {
	a := start(t)
	nc, _ := net.Dial("tcp", a)
	nc.Write([]byte("not json\n{\"t\":\"submit\"}\n{\"t\":\"hello\",\"name\":\"ok\"}\n"))
	r := bufio.NewReader(nc)
	nc.SetReadDeadline(time.Now().Add(2 * time.Second))
	line, err := r.ReadString('\n')
	if err != nil || !strings.Contains(line, "welcome") {
		t.Fatal(line, err)
	}
}

func TestControlCharsAreStripped(t *testing.T) {
	a := start(t)
	h := dial(t, a, "h\x1b[2Jx")
	h.send(map[string]any{"t": "create", "name": "room\x1b]0;pwn\x07"})
	h.want("joined")
	h.send(map[string]any{"t": "setmap", "map": map[string]any{"md5": md5a, "title": "T\x1b[2J\u009b31m", "artist": "A\x07", "ver": "V\x1b"}})
	var room map[string]any
	for {
		room = h.want("room")["room"].(map[string]any)
		if room["map"] != nil {
			break
		}
	}
	raw, _ := json.Marshal(room)
	for _, r := range string(raw) {
		if r < 0x20 || (r >= 0x7f && r < 0xa0) {
			t.Fatalf("control character %q survived: %s", r, raw)
		}
	}
}
