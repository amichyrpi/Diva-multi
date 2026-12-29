package main

import (
	"testing"
	"time"
)

// A client that never received a launch cannot send loaded or finish.
func TestAwayAtStartSitsOut(t *testing.T) {
	for _, tc := range []struct {
		name         string
		ready, force bool
	}{
		{"ready", true, false},
		{"unready", false, false},
		{"forced", false, true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			url := startServer(t)
			host, guest := connect(t, url, "Host"), connect(t, url, "Guest")
			joinInOrder(host, guest, "r")
			if tc.ready {
				guest.send("ready", ReadyMsg{Ready: true})
				host.expectRoom(func(r RoomMsg) bool { return len(r.Players) == 2 && r.Players[1].Ready })
			}
			guest.conn.CloseNow()
			host.expectRoom(func(r RoomMsg) bool { return len(r.Players) == 2 && r.Players[1].Away })
			pick := validPick(54)
			pick.Force = tc.force
			host.send("start", pick)
			host.expect("start", nil)
			back := connectResume(t, url, "Guest", guest.token)
			var room RoomMsg
			back.expect("room", &room)
			if len(room.Players) != 2 || room.Players[1].Playing || back.id != guest.id || room.State != StatePlaying {
				t.Fatalf("guest should keep the slot but sit this one out: %+v", room)
			}
			host.send("loaded", nil)
			host.expect("go", nil)
			host.send("finish", FinishMsg{})
			var res ResultsMsg
			back.expect("results", &res)
			if len(res.Players) != 1 || res.Players[0].ID != host.id {
				t.Fatalf("unexpected results: %+v", res)
			}
			back.send("ready", ReadyMsg{Ready: true})
			back.expectRoom(func(r RoomMsg) bool { return r.State == StateLobby && r.Players[1].Ready })
		})
	}
}

// The socket dropped before start, but the server didn't detect it until after start.
func TestResumeWithoutLaunchReleasesRound(t *testing.T) {
	url, _, host, guest := roundOf(t)
	host.send("finish", FinishMsg{})
	host.expectNoneBeforeMarker("results")
	back := connectHello(t, url, HelloMsg{Name: "Guest", Version: ProtocolVersion, Resume: guest.token, Resumable: true, NoStart: true})
	host.expect("results", nil)
	back.expectRoom(func(r RoomMsg) bool { return r.State == StateLobby && !r.Players[1].Playing })
}

func waitForAllAway(t *testing.T, room *Room) {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		room.mu.Lock()
		allAway := len(room.members) > 0
		for _, m := range room.members {
			allAway = allAway && m.away
		}
		room.mu.Unlock()
		if allAway {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatal("players did not detach")
}

func TestJoinWhenHostAway(t *testing.T) {
	url, hub := startServerHub(t)
	host := connect(t, url, "Host")
	host.send("join", JoinMsg{Room: "r"})
	host.expect("room", nil)
	host.conn.CloseNow()
	waitForAllAway(t, hub.Room("r"))
	guest := connect(t, url, "Guest")
	guest.send("join", JoinMsg{Room: "r"})
	var room RoomMsg
	guest.expect("room", &room)
	if room.Host != guest.id {
		t.Fatalf("newcomer has no host controls: %+v", room)
	}
	guest.send("host", PlayerRefMsg{ID: host.id})
	guest.expectError("disconnected")
	guest.send("pick", validPick(54))
	guest.expectRoom(func(r RoomMsg) bool { return r.Pick != nil })
	back := connectResume(t, url, "Host", host.token)
	back.expect("room", &room)
	if room.Host != guest.id {
		t.Fatal("resuming took host from a connected player")
	}
}

func TestFirstResumeBecomesHost(t *testing.T) {
	url, hub := startServerHub(t)
	host, guest := connect(t, url, "Host"), connect(t, url, "Guest")
	joinInOrder(host, guest, "r")
	guest.conn.CloseNow()
	host.expectRoom(func(r RoomMsg) bool { return len(r.Players) == 2 && r.Players[1].Away })
	host.conn.CloseNow()
	waitForAllAway(t, hub.Room("r"))
	back := connectResume(t, url, "Guest", guest.token)
	var room RoomMsg
	back.expect("room", &room)
	if room.Host != back.id {
		t.Fatalf("first returner did not become host: %+v", room)
	}
}

// The client must distinguish a new session from a resume even if both servers assign ID 1.
func TestRestartGivesFreshTokenAndAcceptsRejoin(t *testing.T) {
	first := connect(t, startServer(t), "Player")
	first.send("join", JoinMsg{Room: "r"})
	first.expect("room", nil)
	first.conn.CloseNow()

	back := connectResume(t, startServer(t), "Player", first.token)
	if back.id != first.id || back.token == "" || back.token == first.token {
		t.Fatal("expected a reused player ID with a fresh session token")
	}
	back.send("join", JoinMsg{Room: "r"})
	var room RoomMsg
	back.expect("room", &room)
	if room.Host != back.id || len(room.Players) != 1 || room.Name != "r" {
		t.Fatalf("rejoin after restart: %+v", room)
	}
}

func TestReplaceOnlyAwayPlayerMidRound(t *testing.T) {
	url, hub := startServerHub(t)
	old := connect(t, url, "Solo")
	old.send("join", JoinMsg{Room: "r"})
	old.expect("room", nil)
	old.send("start", validPick(54))
	old.expect("start", nil)
	old.conn.CloseNow()
	waitForAllAway(t, hub.Room("r"))
	fresh := connect(t, url, "Solo")
	fresh.send("join", JoinMsg{Room: "r"})
	var room RoomMsg
	fresh.expect("room", &room)
	if room.State != StateLobby || room.Host != fresh.id || len(room.Players) != 1 {
		t.Fatalf("replacement inherited an abandoned round: %+v", room)
	}
}
