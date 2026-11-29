package main

import (
	"bufio"
	"bytes"
	"context"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
)

func TestNormalizeVitaAddr(t *testing.T) {
	cases := []struct {
		in   string
		want string
	}{
		{"192.168.1.50", "192.168.1.50:1337"},
		{"192.168.1.50:2121", "192.168.1.50:2121"},
		{"ftp://192.168.1.50", "192.168.1.50:1337"},
		{"ftp://192.168.1.50:1337/ux0:/", "192.168.1.50:1337"},
	}
	for _, c := range cases {
		got, err := normalizeVitaAddr(c.in)
		if err != nil || got != c.want {
			t.Errorf("%q -> (%q, %v), want %q", c.in, got, err, c.want)
		}
	}
	for _, bad := range []string{"", "   ", "192.168.1.50:99999", "192.168.1.50:abc"} {
		if _, err := normalizeVitaAddr(bad); err == nil {
			t.Errorf("%q: expected error", bad)
		}
	}
}

func TestLooksLikeVitaAddr(t *testing.T) {
	for _, yes := range []string{"192.168.1.50", "192.168.1.50:1337", "ftp://10.0.0.42"} {
		if !looksLikeVitaAddr(yes) {
			t.Errorf("expected true for %q", yes)
		}
	}
	for _, no := range []string{"", "/Volumes/VITA", `E:\`, "/mnt/vita", "myfolder"} {
		if looksLikeVitaAddr(no) {
			t.Errorf("expected false for %q", no)
		}
	}
}

// mockVitaFTP implements the exact VitaShell (ftpvita) FTP subset used by deployFTP.
type mockVitaFTP struct {
	ln     net.Listener
	mu     sync.Mutex
	files  map[string][]byte
	stores map[string]int
}

func startMockVitaFTP(t *testing.T) *mockVitaFTP {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	s := &mockVitaFTP{ln: ln, files: map[string][]byte{}, stores: map[string]int{}}
	go s.serve()
	t.Cleanup(func() { ln.Close() })
	return s
}

func (s *mockVitaFTP) serve() {
	for {
		c, err := s.ln.Accept()
		if err != nil {
			return
		}
		go s.handle(c)
	}
}

func (s *mockVitaFTP) handle(conn net.Conn) {
	defer conn.Close()
	r := bufio.NewReader(conn)
	write := func(line string) { fmt.Fprintf(conn, "%s\r\n", line) }
	write("220 VitaShell FTP ready")
	cwd := "/"
	var dataLn net.Listener
	defer func() {
		if dataLn != nil {
			dataLn.Close()
		}
	}()
	for {
		line, err := r.ReadString('\n')
		if err != nil {
			return
		}
		line = strings.TrimRight(line, "\r\n")
		parts := strings.SplitN(line, " ", 2)
		verb := strings.ToUpper(parts[0])
		arg := ""
		if len(parts) > 1 {
			arg = parts[1]
		}
		switch verb {
		case "USER":
			write("331 Password required")
		case "PASS":
			write("230 Logged in")
		case "TYPE":
			write("200 Type set to I")
		case "CWD":
			if strings.HasPrefix(arg, "/") || strings.HasPrefix(arg, "ux0:") {
				cwd = "/" + strings.Trim(arg, "/")
			} else {
				cwd = strings.TrimRight(cwd, "/") + "/" + strings.Trim(arg, "/")
			}
			write("250 CWD ok")
		case "MKD":
			write("257 Created")
		case "SIZE":
			key := strings.TrimRight(cwd, "/") + "/" + arg
			s.mu.Lock()
			data, ok := s.files[key]
			s.mu.Unlock()
			if !ok {
				write("550 Not found")
			} else {
				write(fmt.Sprintf("213 %d", len(data)))
			}
		case "PASV":
			if dataLn != nil {
				dataLn.Close()
			}
			var err error
			dataLn, err = net.Listen("tcp", "127.0.0.1:0")
			if err != nil {
				write("425 Can't open data connection")
				continue
			}
			port := dataLn.Addr().(*net.TCPAddr).Port
			write(fmt.Sprintf("227 Entering Passive Mode (127,0,0,1,%d,%d)", port/256, port%256))
		case "STOR":
			if dataLn == nil {
				write("425 No PASV")
				continue
			}
			dc, err := dataLn.Accept()
			dataLn.Close()
			dataLn = nil
			if err != nil {
				write("425 Accept failed")
				continue
			}
			write("150 Opening data connection")
			payload, _ := io.ReadAll(dc)
			dc.Close()
			key := strings.TrimRight(cwd, "/") + "/" + arg
			s.mu.Lock()
			s.files[key] = payload
			s.stores[key]++
			s.mu.Unlock()
			write("226 Transfer complete")
		case "QUIT":
			write("221 Bye")
			return
		default:
			write("502 Unsupported")
		}
	}
}

func TestDeployFTP(t *testing.T) {
	srv := startMockVitaFTP(t)
	dir := t.TempDir()
	vpk := filepath.Join(dir, "infected.vpk")
	iso := filepath.Join(dir, "Infected.iso")
	vpkData := bytes.Repeat([]byte("VPK"), 1024)
	isoData := bytes.Repeat([]byte("ISO"), 2048)
	os.WriteFile(vpk, vpkData, 0o644)
	os.WriteFile(iso, isoData, 0o644)

	var out bytes.Buffer
	rep := NewReporter(&out, false, false, 1)
	rep.Step("Sending to your PS Vita")
	if err := deployFTP(context.Background(), srv.ln.Addr().String(), vpk, iso, false, rep); err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(srv.files["/ux0:/infected.vpk"], vpkData) {
		t.Fatalf("vpk mismatch (%d bytes)", len(srv.files["/ux0:/infected.vpk"]))
	}
	if !bytes.Equal(srv.files["/ux0:/data/infected/Infected.iso"], isoData) {
		t.Fatalf("iso mismatch (%d bytes)", len(srv.files["/ux0:/data/infected/Infected.iso"]))
	}

	// Second deploy: ISO already matches size and must NOT be re-uploaded.
	if err := deployFTP(context.Background(), srv.ln.Addr().String(), vpk, iso, false, rep); err != nil {
		t.Fatal(err)
	}
	if srv.stores["/ux0:/infected.vpk"] != 2 {
		t.Fatalf("vpk store count %d, want 2", srv.stores["/ux0:/infected.vpk"])
	}
	if srv.stores["/ux0:/data/infected/Infected.iso"] != 1 {
		t.Fatalf("iso store count %d, want 1 (should skip matching size)", srv.stores["/ux0:/data/infected/Infected.iso"])
	}
}

func TestDeployUSB(t *testing.T) {
	srcDir := t.TempDir()
	usbDir := t.TempDir()
	vpk := filepath.Join(srcDir, "infected.vpk")
	iso := filepath.Join(srcDir, "Infected.iso")
	vpkData := []byte("vpk-payload")
	isoData := []byte("iso-payload-12345")
	os.WriteFile(vpk, vpkData, 0o644)
	os.WriteFile(iso, isoData, 0o644)

	var out bytes.Buffer
	rep := NewReporter(&out, false, false, 1)
	if err := deployUSB(context.Background(), usbDir, vpk, iso, false, rep); err != nil {
		t.Fatal(err)
	}
	gotVPK, err := os.ReadFile(filepath.Join(usbDir, "infected.vpk"))
	if err != nil || !bytes.Equal(gotVPK, vpkData) {
		t.Fatalf("usb vpk: %v %q", err, gotVPK)
	}
	gotISO, err := os.ReadFile(filepath.Join(usbDir, "data", "infected", "Infected.iso"))
	if err != nil || !bytes.Equal(gotISO, isoData) {
		t.Fatalf("usb iso: %v %q", err, gotISO)
	}
}
