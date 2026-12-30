package main

import "testing"

func (c *testClient) phase(phase string) *selection {
	c.t.Helper()
	return c.expectRoom(func(r RoomMsg) bool { return r.Selection != nil && r.Selection.Phase == phase }).Selection
}

// Exercise the same transitions as the timers without waiting a minute per test.
func (r *Room) expirePhase(t *testing.T, phase string) {
	t.Helper()
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.vote == nil || r.vote.Phase != phase {
		t.Fatalf("expected %s", phase)
	}
	r.advanceSelection(true)
}

func TestSelection(t *testing.T) {
	for _, timeout := range []bool{false, true} {
		t.Run(map[bool]string{true: "timeouts", false: "confirmed"}[timeout], func(t *testing.T) {
			url, h := startServerHub(t)
			a, b := connect(t, url, "A"), connect(t, url, "B")
			joinInOrder(a, b, "Vote")
			r := h.Room("Vote")
			b.send("session", struct{}{})
			b.expectError("only the host")
			a.send("session", struct{}{})
			id := a.phase("prepare").Serial
			for _, c := range []*testClient{a, b} {
				c.send("entered", map[string]int{"serial": id, "pv": 54})
			}
			songs := a.phase("songs")
			if songs.Remaining < 29000 || songs.Remaining > 30000 {
				t.Fatal(songs.Remaining)
			}
			a.send("start", validPick(7))
			a.send("vote", map[string]int{"serial": id - 1, "pv": 3})
			if timeout {
				a.send("vote", map[string]int{"serial": id, "pv": -1})
				a.expectRoom(func(m RoomMsg) bool { return m.Selection != nil && m.Selection.Players[0].Chosen })
				r.expirePhase(t, "songs")
			} else {
				a.send("vote", map[string]int{"serial": id, "pv": 7})
				a.send("vote", map[string]int{"serial": id, "pv": 54})
				b.send("vote", map[string]int{"serial": id, "pv": 8})
			}
			wheel := a.phase("spin")
			other := b.phase("spin")
			if len(wheel.Tickets) != 2 || wheel.Winner != other.Winner || wheel.Tickets[wheel.Winner] != other.Tickets[other.Winner] {
				t.Fatalf("draw %+v %+v", wheel, other)
			}
			if timeout && wheel.Tickets[wheel.Winner].PV != 54 || !timeout && (wheel.Tickets[0].PV != 7 || wheel.Tickets[1].PV != 8) {
				t.Fatal(wheel.Tickets)
			}
			for _, c := range []*testClient{a, b} {
				c.send("charts", map[string]any{"serial": id, "mask": 22, "chart": 3, "modules": []int{c.id, 0, 0, 0, 0, 0}})
				c.send("chat", ChatMsg{Text: "synced"})
				var chat ChatOutMsg
				for chat.From != c.id {
					c.expect("chat", &chat)
				}
			}
			r.expirePhase(t, "spin")
			d := a.phase("difficulty")
			if d.Remaining < 14000 || d.Remaining > 15000 {
				t.Fatal(d.Remaining)
			}
			a.send("difficulty", map[string]int{"serial": id, "chart": 0})
			a.send("difficulty", map[string]int{"serial": id, "chart": 4})
			a.expectRoom(func(m RoomMsg) bool { return m.Selection != nil && m.Selection.Players[0].Locked })
			if timeout {
				r.expirePhase(t, "difficulty")
			} else {
				b.send("difficulty", map[string]int{"serial": id, "chart": 1})
			}
			var pa, pb PickMsg
			a.expect("start", &pa)
			b.expect("start", &pb)
			if len(pb.Modules) != 6 || int(pb.Modules[0]) != a.id {
				t.Fatal(pb.Modules)
			}
			if !pa.Selected || !pb.Selected || pa.PV != wheel.Tickets[wheel.Winner].PV || pa.PV != pb.PV || pa.Difficulty != 3 || pa.Edition != 1 || pb.Difficulty != map[bool]int{true: 2, false: 1}[timeout] || pb.Edition != 0 {
				t.Fatalf("picks %+v %+v", pa, pb)
			}
			for _, c := range []*testClient{a, b} {
				c.send("loaded", struct{}{})
			}
			for _, c := range []*testClient{a, b} {
				c.expect("go", nil)
				c.send("finish", FinishMsg{})
			}
			var results ResultsMsg
			a.expect("results", &results)
			if len(results.Players) != 2 || *results.Players[0].Chart != 4 || *results.Players[1].Chart != pb.Difficulty {
				t.Fatal(results)
			}
		})
	}
}

func TestSelectionMissingSong(t *testing.T) {
	url := startServer(t)
	a, b := connect(t, url, "A"), connect(t, url, "B")
	joinInOrder(a, b, "room")
	a.send("session", struct{}{})
	id := a.phase("prepare").Serial
	for _, c := range []*testClient{a, b} {
		c.send("entered", map[string]int{"serial": id, "pv": -1})
	}
	a.phase("songs")
	a.send("vote", map[string]int{"serial": id, "pv": -1})
	b.send("vote", map[string]int{"serial": id, "pv": 9})
	w := a.phase("spin")
	if len(w.Tickets) != 1 || w.Tickets[0].PV != 9 {
		t.Fatal(w.Tickets)
	}
	a.send("charts", map[string]int{"serial": id, "mask": 0, "chart": 1})
	a.expectRoom(func(m RoomMsg) bool { return m.Selection == nil && m.State == StateLobby })
	a.send("session", struct{}{})
	if a.phase("prepare").Serial == id {
		t.Fatal("reused session")
	}
	b.send("leave", struct{}{})
	a.expectRoom(func(m RoomMsg) bool { return m.Selection == nil && len(m.Players) == 1 })
}
