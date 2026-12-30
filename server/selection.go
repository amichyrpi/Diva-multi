package main

import (
	"math/rand/v2"
	"time"
)

// All transitions, including the timer callback, run under Room.mu.
type ticket struct {
	ID    int    `json:"id"`
	PV    int    `json:"pv"`
	Title string `json:"title"`
}

type ballot struct {
	ID               int  `json:"id"`
	Entered          bool `json:"entered"`
	Chosen           bool `json:"chosen"`
	Locked           bool `json:"locked"`
	fallback, choice ticket
	mask, chart      int
}

type selection struct {
	Serial    int       `json:"serial"`
	Phase     string    `json:"phase"`
	Remaining int64     `json:"remaining"`
	Players   []*ballot `json:"players"`
	Tickets   []ticket  `json:"tickets,omitempty"`
	Winner    int       `json:"winner"`
	deadline  time.Time
	timer     *time.Timer
	modules   []int32
}

type selectionInput struct {
	Modules []int32 `json:"modules"`
	Serial  int     `json:"serial"`
	PV      *int    `json:"pv"`
	Title   string  `json:"title"`
	Mask    int     `json:"mask"`
	Chart   *int    `json:"chart"` // 0..4, including Extra Extreme
}

func (v *selection) player(id int) *ballot {
	for _, b := range v.Players {
		if b.ID == id {
			return b
		}
	}
	return nil
}

func (r *Room) stopSelection(reason string) {
	if r.vote == nil {
		return
	}
	r.vote.timer.Stop()
	r.vote = nil
	if reason != "" {
		r.system("Selection cancelled: %s", reason)
	}
}

func (r *Room) phase(phase string, duration time.Duration) {
	v := r.vote
	if v.timer != nil {
		v.timer.Stop()
	}
	v.Phase, v.deadline = phase, time.Now().Add(duration)
	v.timer = time.AfterFunc(duration, func() {
		r.mu.Lock()
		defer r.mu.Unlock()
		if !r.closed && r.vote == v && v.Phase == phase {
			r.advanceSelection(true)
		}
	})
}

func (r *Room) beginSelection(c *Client) {
	if c.id != r.host || r.state != StateLobby || r.vote != nil {
		c.SendError("only the host can start a session in an idle room")
		return
	}
	r.serial++
	r.vote = &selection{Serial: r.serial, Winner: -1}
	for _, m := range r.members {
		if !m.away {
			r.vote.Players = append(r.vote.Players, &ballot{ID: m.c.id})
		}
	}
	r.hover, r.pick = -1, nil
	r.phase("prepare", 45*time.Second)
	r.broadcastState()
}

func (r *Room) selectionInput(c *Client, env Envelope) {
	v := r.vote
	if v == nil {
		return
	}
	b := v.player(c.id)
	if b == nil {
		return
	}
	m, ok := decode[selectionInput](c, env.Data)
	if !ok || m.Serial != v.Serial {
		return
	}
	if !time.Now().Before(v.deadline) {
		r.advanceSelection(true)
		return
	}
	switch env.Type {
	case "entered", "vote":
		if m.PV == nil || *m.PV < -1 || *m.PV > 2147483647 {
			return
		}
		t := ticket{c.id, *m.PV, cleanText(m.Title, MaxTitleLen)}
		if env.Type == "entered" && v.Phase == "prepare" && !b.Entered {
			b.Entered, b.fallback = true, t
		} else if env.Type == "vote" && v.Phase == "songs" && !b.Chosen {
			b.Chosen, b.choice = true, t
		} else {
			return
		}
	case "charts":
		if v.Phase != "spin" || b.mask != 0 || m.Mask < 0 || m.Mask > 31 || m.Chart == nil || *m.Chart < 0 || *m.Chart > 4 {
			return
		}
		if m.Mask == 0 {
			r.stopSelection(c.name + " has no playable chart for this song")
			r.broadcastState()
			return
		}
		if c.id == r.host && len(m.Modules) == 6 {
			v.modules = m.Modules
		}
		b.mask = m.Mask
		// Prefer the easier chart on a tie when the last difficulty isn't available.
		best := 6
		for i := 0; i < 5; i++ {
			distance := i - *m.Chart
			if distance < 0 {
				distance = -distance
			}
			if b.mask&(1<<i) != 0 && distance < best {
				best, b.chart = distance, i
			}
		}
		return // the wheel always runs its full duration
	case "difficulty":
		if v.Phase != "difficulty" || b.Locked || m.Chart == nil || *m.Chart < 0 || *m.Chart > 4 || b.mask&(1<<*m.Chart) == 0 {
			return
		}
		b.Locked, b.chart = true, *m.Chart
	default:
		return
	}
	r.advanceSelection(false)
}

func (r *Room) advanceSelection(timeout bool) {
	v := r.vote
	if !timeout {
		for _, b := range v.Players {
			if (v.Phase == "prepare" && !b.Entered) || (v.Phase == "songs" && !b.Chosen) || (v.Phase == "difficulty" && !b.Locked) {
				r.broadcastState()
				return
			}
		}
	}
	switch v.Phase {
	case "prepare":
		if timeout {
			r.stopSelection("not everyone reached song select")
		} else {
			r.phase("songs", 30*time.Second)
		}
	case "songs":
		for _, b := range v.Players {
			if b.Chosen && b.choice.PV >= 0 {
				v.Tickets = append(v.Tickets, b.choice)
			}
		}
		if len(v.Tickets) == 0 {
			for _, b := range v.Players {
				if b.fallback.PV >= 0 {
					v.Tickets = append(v.Tickets, b.fallback)
				}
			}
		}
		if len(v.Tickets) == 0 {
			r.stopSelection("no song available")
			break
		}
		v.Winner = rand.IntN(len(v.Tickets))
		r.phase("spin", 5*time.Second)
	case "spin":
		for _, b := range v.Players {
			if b.mask == 0 {
				r.stopSelection("missing chart availability")
				r.broadcastState()
				return
			}
		}
		r.phase("difficulty", 15*time.Second)
	case "difficulty":
		t := v.Tickets[v.Winner]
		// The room summary uses the host chart. Each participant gets a
		// separate start message and their own chart in the standings.
		r.pick = &PickMsg{PV: t.PV, Title: t.Title, Selected: true, Modules: v.modules}
		r.pick.setChart(v.player(r.host).chart)
		if err := r.startRound(true, true); err != "" {
			r.stopSelection(err)
			break
		}
		return
	}
	r.broadcastState()
}

func (p *PickMsg) setChart(chart int) {
	p.Difficulty, p.Edition = min(3, chart), 0
	if chart == 4 {
		p.Edition = 1
	}
}
