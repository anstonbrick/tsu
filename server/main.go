// tsu-server — the small online service for tsu!: shared leaderboards and multiplayer rooms.
//
// Transport is plain TCP carrying one JSON object per line (no websockets, no dependencies). There are no
// accounts: a connection just says who it is (`hello`), so run it for friends / on a LAN / over a VPN, not as
// a public competitive service. It is its own thing; it has nothing to do with osu!'s servers.
package main

import (
	"bufio"
	"encoding/json"
	"flag"
	"log"
	"net"
	"os"
	"sort"
	"strings"
	"sync"
	"time"
	"unicode"
	"unicode/utf8"
)

const (
	maxLine      = 64 << 10
	maxPerRoom   = 16
	maxRooms     = 64
	maxName      = 24
	goDelayMs    = 4000
	boardEveryMs = 250
	maxBoardKeep = 100
)

// ───────────── wire types ─────────────

type Score struct {
	Score int64   `json:"score"`
	Acc   float64 `json:"acc"`
	Combo int     `json:"combo"`
	Rank  string  `json:"rank,omitempty"`
	Mods  int     `json:"mods,omitempty"`
	N300  int     `json:"n300,omitempty"`
	N100  int     `json:"n100,omitempty"`
	N50   int     `json:"n50,omitempty"`
	Miss  int     `json:"miss,omitempty"`
	HP    float64 `json:"hp,omitempty"`
}

type MapInfo struct {
	MD5    string  `json:"md5"`
	SetID  int     `json:"setId,omitempty"`
	Title  string  `json:"title"`
	Artist string  `json:"artist"`
	Ver    string  `json:"ver"`
	Stars  float64 `json:"stars,omitempty"`
	Len    int     `json:"len,omitempty"` // seconds
}

type Msg struct {
	T     string   `json:"t"`
	Name  string   `json:"name,omitempty"`
	V     int      `json:"v,omitempty"`
	C     int64    `json:"c,omitempty"`
	ID    int      `json:"id,omitempty"`
	Max   int      `json:"max,omitempty"`
	Ready *bool    `json:"ready,omitempty"`
	Map   *MapInfo `json:"map,omitempty"`
	MD5   string   `json:"md5,omitempty"`
	N     int      `json:"n,omitempty"`
	S     *Score   `json:"s,omitempty"`
}

type LBEntry struct {
	Name string `json:"name"`
	Score
	When int64 `json:"when"`
}

// ───────────── state ─────────────

type Conn struct {
	id    int
	name  string
	nc    net.Conn
	out   chan []byte
	room  *Room
	ready bool
	prog  Score
	fin   bool
	done  chan struct{}
}

type Room struct {
	id      int
	name    string
	host    *Conn
	max     int
	players []*Conn
	m       *MapInfo
	state   string // lobby | playing
	dirty   bool
	timer   *time.Timer
	last    []map[string]any // last results
}

type Server struct {
	mu     sync.Mutex
	nextID int
	conns  map[int]*Conn
	rooms  map[int]*Room
	lb     map[string][]LBEntry
	dbPath string
	saveCh chan struct{}
}

func nowMs() int64 { return time.Now().UnixMilli() }

func clean(s string, n int) string {
	var b strings.Builder
	cnt := 0
	for _, r := range s {
		if unicode.IsControl(r) || r == utf8.RuneError {
			continue
		}
		b.WriteRune(r)
		cnt++
		if cnt >= n {
			break
		}
	}
	return strings.TrimSpace(b.String())
}

func validMD5(s string) bool {
	if len(s) != 32 {
		return false
	}
	for _, c := range s {
		if !(c >= '0' && c <= '9' || c >= 'a' && c <= 'f') {
			return false
		}
	}
	return true
}

func (c *Conn) send(v any) {
	b, err := json.Marshal(v)
	if err != nil {
		return
	}
	select {
	case c.out <- append(b, '\n'):
	default: // reader too slow: drop the connection rather than block everyone
		c.nc.Close()
	}
}

func NewServer(db string) *Server {
	s := &Server{conns: map[int]*Conn{}, rooms: map[int]*Room{}, lb: map[string][]LBEntry{}, dbPath: db, saveCh: make(chan struct{}, 1)}
	if db != "" {
		if b, err := os.ReadFile(db); err == nil {
			_ = json.Unmarshal(b, &s.lb)
		}
	}
	go s.saver()
	return s
}

func (s *Server) saver() {
	for range s.saveCh {
		time.Sleep(500 * time.Millisecond)
		if s.dbPath == "" {
			continue
		}
		s.mu.Lock()
		b, _ := json.Marshal(s.lb)
		s.mu.Unlock()
		tmp := s.dbPath + ".tmp"
		if os.WriteFile(tmp, b, 0o644) == nil {
			_ = os.Rename(tmp, s.dbPath)
		}
	}
}

func (s *Server) markDirty() {
	select {
	case s.saveCh <- struct{}{}:
	default:
	}
}

// ───────────── connection loop ─────────────

func (s *Server) serve(nc net.Conn) {
	c := &Conn{nc: nc, out: make(chan []byte, 256), done: make(chan struct{})}
	go func() {
		for {
			select {
			case b := <-c.out:
				nc.SetWriteDeadline(time.Now().Add(10 * time.Second))
				if _, err := nc.Write(b); err != nil {
					nc.Close()
					return
				}
			case <-c.done:
				return
			}
		}
	}()
	defer func() {
		s.mu.Lock()
		s.drop(c)
		s.mu.Unlock()
		close(c.done)
		nc.Close()
	}()
	sc := bufio.NewScanner(nc)
	sc.Buffer(make([]byte, 0, 4096), maxLine)
	var win time.Time
	n := 0
	for sc.Scan() {
		nc.SetReadDeadline(time.Now().Add(2 * time.Minute))
		if time.Since(win) > time.Second { // crude flood guard: 200 msgs / s
			win, n = time.Now(), 0
		}
		if n++; n > 200 {
			continue
		}
		var m Msg
		if json.Unmarshal(sc.Bytes(), &m) != nil {
			continue
		}
		s.mu.Lock()
		s.handle(c, &m)
		s.mu.Unlock()
	}
}

func (s *Server) uniqueName(want string) string {
	want = clean(want, maxName)
	if want == "" {
		want = "player"
	}
	name := want
	for i := 2; ; i++ {
		taken := false
		for _, o := range s.conns {
			if o.name == name {
				taken = true
				break
			}
		}
		if !taken {
			return name
		}
		name = want + "#" + itoa(i)
	}
}

func itoa(i int) string { b, _ := json.Marshal(i); return string(b) }

func (s *Server) handle(c *Conn, m *Msg) {
	if c.name == "" {
		if m.T != "hello" {
			return
		}
		s.nextID++
		c.id = s.nextID
		c.name = s.uniqueName(m.Name)
		s.conns[c.id] = c
		c.send(map[string]any{"t": "welcome", "id": c.id, "name": c.name, "now": nowMs()})
		return
	}
	switch m.T {
	case "ping":
		c.send(map[string]any{"t": "pong", "c": m.C, "now": nowMs()})
	case "submit":
		s.submit(c, m)
	case "top":
		s.top(c, m)
	case "rooms":
		c.send(map[string]any{"t": "rooms", "rooms": s.roomList()})
	case "create":
		if c.room != nil || len(s.rooms) >= maxRooms {
			c.send(map[string]any{"t": "error", "msg": "can't create a room"})
			return
		}
		s.nextID++
		mx := m.Max
		if mx < 2 || mx > maxPerRoom {
			mx = 8
		}
		nm := clean(m.Name, 32)
		if nm == "" {
			nm = c.name + "'s room"
		}
		r := &Room{id: s.nextID, name: nm, host: c, max: mx, state: "lobby"}
		s.rooms[r.id] = r
		s.enter(c, r)
	case "join":
		r := s.rooms[m.ID]
		if c.room != nil || r == nil || len(r.players) >= r.max || r.state != "lobby" {
			c.send(map[string]any{"t": "error", "msg": "can't join that room"})
			return
		}
		s.enter(c, r)
	case "leave":
		s.leave(c)
		c.send(map[string]any{"t": "left"})
	case "setmap":
		if r := c.room; r != nil && r.host == c && r.state == "lobby" && m.Map != nil && validMD5(m.Map.MD5) {
			mi := *m.Map
			mi.Title, mi.Artist, mi.Ver = clean(mi.Title, 80), clean(mi.Artist, 80), clean(mi.Ver, 60)
			if mi.Len < 0 || mi.Len > 3600*3 {
				mi.Len = 0
			}
			r.m = &mi
			for _, p := range r.players {
				p.ready = false
			}
			s.roomChanged(r)
		}
	case "ready":
		if r := c.room; r != nil && r.state == "lobby" && m.Ready != nil {
			c.ready = *m.Ready
			s.roomChanged(r)
		}
	case "start":
		s.start(c)
	case "prog":
		if r := c.room; r != nil && r.state == "playing" && m.S != nil && !c.fin {
			c.prog = sane(*m.S)
			r.dirty = true
		}
	case "fin":
		if r := c.room; r != nil && r.state == "playing" && m.S != nil && !c.fin {
			c.prog = sane(*m.S)
			c.fin = true
			r.dirty = true
			s.maybeFinish(r)
		}
	}
}

func sane(s Score) Score {
	if s.Score < 0 {
		s.Score = 0
	}
	if s.Acc < 0 || s.Acc != s.Acc {
		s.Acc = 0
	}
	if s.Acc > 1 {
		s.Acc = 1
	}
	if s.HP < 0 || s.HP > 1 {
		s.HP = 0
	}
	if s.Combo < 0 {
		s.Combo = 0
	}
	s.Rank = clean(s.Rank, 3)
	return s
}

// ───────────── leaderboard ─────────────

func (s *Server) submit(c *Conn, m *Msg) {
	if m.S == nil || !validMD5(m.MD5) || m.S.Mods&16 != 0 || m.S.Score <= 0 || m.S.Score > 2_000_000_000_000 || m.S.Acc < 0 || m.S.Acc > 1 {
		c.send(map[string]any{"t": "error", "msg": "score rejected"})
		return
	}
	sc := sane(*m.S)
	list := s.lb[m.MD5]
	best := true
	found := false
	for i := range list {
		if list[i].Name == c.name {
			found = true
			if list[i].Score.Score >= sc.Score {
				best = false
			} else {
				list[i] = LBEntry{Name: c.name, Score: sc, When: time.Now().Unix()}
			}
		}
	}
	if !found {
		list = append(list, LBEntry{Name: c.name, Score: sc, When: time.Now().Unix()})
	}
	sort.SliceStable(list, func(i, j int) bool { return list[i].Score.Score > list[j].Score.Score })
	if len(list) > maxBoardKeep {
		list = list[:maxBoardKeep]
	}
	s.lb[m.MD5] = list
	place := 0
	for i, e := range list {
		if e.Name == c.name {
			place = i + 1
		}
	}
	s.markDirty()
	c.send(map[string]any{"t": "submitted", "md5": m.MD5, "place": place, "best": best, "total": len(list)})
}

func (s *Server) top(c *Conn, m *Msg) {
	if !validMD5(m.MD5) {
		return
	}
	n := m.N
	if n <= 0 || n > 50 {
		n = 10
	}
	list := s.lb[m.MD5]
	if len(list) > n {
		list = list[:n]
	}
	if list == nil {
		list = []LBEntry{}
	}
	c.send(map[string]any{"t": "top", "md5": m.MD5, "scores": list, "total": len(s.lb[m.MD5])})
}

// ───────────── rooms ─────────────

func (r *Room) view() map[string]any {
	ps := make([]map[string]any, 0, len(r.players))
	for _, p := range r.players {
		ps = append(ps, map[string]any{"id": p.id, "name": p.name, "ready": p.ready, "host": p == r.host})
	}
	v := map[string]any{"id": r.id, "name": r.name, "host": r.host.name, "max": r.max, "state": r.state, "players": ps}
	if r.m != nil {
		v["map"] = r.m
	}
	if r.last != nil {
		v["last"] = r.last
	}
	return v
}

func (s *Server) roomList() []map[string]any {
	out := []map[string]any{}
	ids := make([]int, 0, len(s.rooms))
	for id := range s.rooms {
		ids = append(ids, id)
	}
	sort.Ints(ids)
	for _, id := range ids {
		r := s.rooms[id]
		e := map[string]any{"id": r.id, "name": r.name, "host": r.host.name, "n": len(r.players), "max": r.max, "state": r.state}
		if r.m != nil {
			e["map"] = r.m
		}
		out = append(out, e)
	}
	return out
}

func (s *Server) enter(c *Conn, r *Room) {
	c.room, c.ready, c.fin = r, false, false
	r.players = append(r.players, c)
	c.send(map[string]any{"t": "joined", "room": r.view()})
	s.roomChanged(r)
}

func (s *Server) roomChanged(r *Room) {
	v := map[string]any{"t": "room", "room": r.view()}
	for _, p := range r.players {
		p.send(v)
	}
}

func (s *Server) leave(c *Conn) {
	r := c.room
	if r == nil {
		return
	}
	c.room, c.ready = nil, false
	for i, p := range r.players {
		if p == c {
			r.players = append(r.players[:i], r.players[i+1:]...)
			break
		}
	}
	if len(r.players) == 0 {
		if r.timer != nil {
			r.timer.Stop()
		}
		delete(s.rooms, r.id)
		return
	}
	if r.host == c {
		r.host = r.players[0]
	}
	s.roomChanged(r)
	if r.state == "playing" {
		s.maybeFinish(r)
	}
}

func (s *Server) drop(c *Conn) {
	s.leave(c)
	if c.id != 0 {
		delete(s.conns, c.id)
	}
}

func (s *Server) start(c *Conn) {
	r := c.room
	if r == nil || r.host != c || r.state != "lobby" {
		return
	}
	if r.m == nil {
		c.send(map[string]any{"t": "error", "msg": "pick a map first"})
		return
	}
	for _, p := range r.players {
		if p != r.host && !p.ready {
			c.send(map[string]any{"t": "error", "msg": "not everyone is ready"})
			return
		}
	}
	r.state = "playing"
	r.last = nil
	for _, p := range r.players {
		p.fin, p.prog = false, Score{}
	}
	at := nowMs() + goDelayMs
	for _, p := range r.players {
		p.send(map[string]any{"t": "go", "at": at, "map": r.m})
	}
	s.roomChanged(r)
	// safety net: results are always produced eventually, even if somebody never reports
	d := time.Duration(r.m.Len+90) * time.Second
	if r.m.Len == 0 {
		d = 15 * time.Minute
	}
	rid := r.id
	r.timer = time.AfterFunc(d, func() {
		s.mu.Lock()
		defer s.mu.Unlock()
		if rr := s.rooms[rid]; rr != nil && rr.state == "playing" {
			s.finish(rr)
		}
	})
}

func (s *Server) maybeFinish(r *Room) {
	for _, p := range r.players {
		if !p.fin {
			return
		}
	}
	s.finish(r)
}

func (s *Server) boardOf(r *Room) []map[string]any {
	ps := append([]*Conn(nil), r.players...)
	sort.SliceStable(ps, func(i, j int) bool { return ps[i].prog.Score > ps[j].prog.Score })
	out := make([]map[string]any, 0, len(ps))
	for _, p := range ps {
		out = append(out, map[string]any{"id": p.id, "name": p.name, "s": p.prog, "fin": p.fin})
	}
	return out
}

func (s *Server) finish(r *Room) {
	if r.timer != nil {
		r.timer.Stop()
	}
	r.state = "lobby"
	r.last = s.boardOf(r)
	for _, p := range r.players {
		p.ready = false
	}
	msg := map[string]any{"t": "results", "players": r.last}
	for _, p := range r.players {
		p.send(msg)
	}
	s.roomChanged(r)
}

func (s *Server) ticker() {
	t := time.NewTicker(boardEveryMs * time.Millisecond)
	for range t.C {
		s.mu.Lock()
		for _, r := range s.rooms {
			if r.state == "playing" && r.dirty {
				r.dirty = false
				msg := map[string]any{"t": "board", "players": s.boardOf(r)}
				for _, p := range r.players {
					p.send(msg)
				}
			}
		}
		s.mu.Unlock()
	}
}

func main() {
	addr := flag.String("addr", ":8795", "listen address")
	db := flag.String("data", "tsu-data.json", "leaderboard file ('' = memory only)")
	flag.Parse()
	s := NewServer(*db)
	go s.ticker()
	ln, err := net.Listen("tcp", *addr)
	if err != nil {
		log.Fatal(err)
	}
	log.Printf("tsu-server listening on %s (leaderboards: %q)", ln.Addr(), *db)
	for {
		nc, err := ln.Accept()
		if err != nil {
			log.Print(err)
			continue
		}
		go s.serve(nc)
	}
}
