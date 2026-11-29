package main

import (
	"bufio"
	"context"
	"fmt"
	"io"
	"net"
	"net/textproto"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"
)

const defaultVitaFTPPort = "1337"

// normalizeVitaAddr turns "192.168.1.50", "ftp://192.168.1.50", or "192.168.1.50:1337" into host:port.
func normalizeVitaAddr(raw string) (string, error) {
	s := strings.TrimSpace(raw)
	s = strings.TrimPrefix(s, "ftp://")
	s = strings.TrimPrefix(s, "FTP://")
	if i := strings.IndexByte(s, '/'); i >= 0 {
		s = s[:i]
	}
	if s == "" {
		return "", userErrorf("Enter your Vita's IP address (for example 192.168.1.50).")
	}
	if host, port, err := net.SplitHostPort(s); err == nil {
		if host == "" || port == "" {
			return "", userErrorf("Invalid Vita address %q (expected IP or IP:PORT).", raw)
		}
		if p, perr := strconv.Atoi(port); perr != nil || p < 1 || p > 65535 {
			return "", userErrorf("Invalid FTP port %q in %q.", port, raw)
		}
		return net.JoinHostPort(host, port), nil
	}
	// Bare IPv4, IPv6, or hostname without port -> default VitaShell FTP port 1337.
	host := strings.Trim(s, "[]")
	if host == "" {
		return "", userErrorf("Invalid Vita address %q.", raw)
	}
	return net.JoinHostPort(host, defaultVitaFTPPort), nil
}

// looksLikeVitaAddr distinguishes a VitaShell FTP IP[:PORT] from a dragged USB folder path.
func looksLikeVitaAddr(s string) bool {
	s = strings.TrimSpace(s)
	if s == "" {
		return false
	}
	if strings.HasPrefix(strings.ToLower(s), "ftp://") {
		return true
	}
	if strings.ContainsAny(s, `/\`) {
		return false
	}
	if host, _, err := net.SplitHostPort(s); err == nil {
		return net.ParseIP(host) != nil
	}
	return net.ParseIP(strings.Trim(s, "[]")) != nil
}

// ---------------------------------------------------------------------------------------------------- VitaShell FTP

type vitaFTP struct {
	conn net.Conn
	host string
	tp   *textproto.Reader
	bw   *bufio.Writer
}

func dialVitaFTP(ctx context.Context, addr string) (*vitaFTP, error) {
	host, _, err := net.SplitHostPort(addr)
	if err != nil {
		return nil, err
	}
	d := net.Dialer{Timeout: 15 * time.Second}
	conn, err := d.DialContext(ctx, "tcp", addr)
	if err != nil {
		return nil, userErrorf("Could not connect to VitaShell FTP at %s (%v). Open VitaShell on your Vita and press SELECT to start FTP.", addr, err)
	}
	c := &vitaFTP{
		conn: conn,
		host: host,
		tp:   textproto.NewReader(bufio.NewReader(conn)),
		bw:   bufio.NewWriter(conn),
	}
	code, msg, err := c.readResp()
	if err != nil || code != 220 {
		c.Close()
		return nil, userErrorf("VitaShell FTP at %s did not greet properly (%d %s).", addr, code, msg)
	}
	code, msg, err = c.cmd("USER anonymous")
	if err != nil {
		c.Close()
		return nil, userErrorf("VitaShell FTP login failed: %v.", err)
	}
	if code == 331 {
		code, msg, err = c.cmd("PASS anonymous")
		if err != nil {
			c.Close()
			return nil, userErrorf("VitaShell FTP password failed: %v.", err)
		}
	}
	if code != 230 && code != 200 {
		c.Close()
		return nil, userErrorf("VitaShell FTP refused anonymous login (%d %s).", code, msg)
	}
	if code, msg, err = c.cmd("TYPE I"); err != nil || code != 200 {
		c.Close()
		return nil, userErrorf("VitaShell FTP refused binary mode (%d %s).", code, msg)
	}
	return c, nil
}

func (c *vitaFTP) Close() {
	if c.conn == nil {
		return
	}
	_ = c.conn.SetDeadline(time.Now().Add(2 * time.Second))
	_, _ = c.bw.WriteString("QUIT\r\n")
	_ = c.bw.Flush()
	_ = c.conn.Close()
	c.conn = nil
}

func (c *vitaFTP) readResp() (int, string, error) {
	_ = c.conn.SetReadDeadline(time.Now().Add(30 * time.Second))
	return c.tp.ReadResponse(0)
}

func (c *vitaFTP) cmd(line string) (int, string, error) {
	_ = c.conn.SetWriteDeadline(time.Now().Add(30 * time.Second))
	if _, err := c.bw.WriteString(line + "\r\n"); err != nil {
		return 0, "", err
	}
	if err := c.bw.Flush(); err != nil {
		return 0, "", err
	}
	return c.readResp()
}

func (c *vitaFTP) cwd(dir string) error {
	code, msg, err := c.cmd("CWD " + dir)
	if err != nil {
		return err
	}
	if code != 250 {
		return fmt.Errorf("CWD %s: %d %s", dir, code, msg)
	}
	return nil
}

func (c *vitaFTP) ensureDir(name string) error {
	if err := c.cwd(name); err == nil {
		return nil
	}
	_, _, _ = c.cmd("MKD " + name) // ignore "already exists"
	return c.cwd(name)
}

// remoteSize queries SIZE <name>; returns (size, true) when the server confirms it exists.
func (c *vitaFTP) remoteSize(name string) (int64, bool) {
	code, msg, err := c.cmd("SIZE " + name)
	if err != nil || code != 213 {
		return 0, false
	}
	fields := strings.Fields(msg)
	if len(fields) == 0 {
		return 0, false
	}
	n, err := strconv.ParseInt(fields[0], 10, 64)
	if err != nil || n < 0 {
		return 0, false
	}
	return n, true
}

func (c *vitaFTP) pasvAddr() (string, error) {
	code, msg, err := c.cmd("PASV")
	if err != nil {
		return "", err
	}
	if code != 227 {
		return "", fmt.Errorf("PASV failed: %d %s", code, msg)
	}
	start := strings.IndexByte(msg, '(')
	end := strings.IndexByte(msg, ')')
	if start < 0 || end <= start+1 {
		return "", fmt.Errorf("cannot parse PASV response %q", msg)
	}
	parts := strings.Split(msg[start+1:end], ",")
	if len(parts) != 6 {
		return "", fmt.Errorf("cannot parse PASV tuple %q", msg)
	}
	var vals [6]int
	for i, p := range parts {
		v, err := strconv.Atoi(strings.TrimSpace(p))
		if err != nil || v < 0 || v > 255 {
			return "", fmt.Errorf("bad PASV number %q", p)
		}
		vals[i] = v
	}
	ip := fmt.Sprintf("%d.%d.%d.%d", vals[0], vals[1], vals[2], vals[3])
	if ip == "0.0.0.0" {
		ip = c.host
	}
	port := vals[4]*256 + vals[5]
	return net.JoinHostPort(ip, strconv.Itoa(port)), nil
}

func (c *vitaFTP) uploadFile(ctx context.Context, localPath, remoteName string, onProgress func(done, total int64)) error {
	f, err := os.Open(localPath)
	if err != nil {
		return err
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil {
		return err
	}
	total := st.Size()

	dataAddr, err := c.pasvAddr()
	if err != nil {
		return err
	}
	d := net.Dialer{Timeout: 15 * time.Second}
	dataConn, err := d.DialContext(ctx, "tcp", dataAddr)
	if err != nil {
		return err
	}
	defer dataConn.Close()

	code, msg, err := c.cmd("STOR " + remoteName)
	if err != nil {
		return err
	}
	if code != 150 && code != 125 {
		return fmt.Errorf("STOR %s refused (%d %s)", remoteName, code, msg)
	}

	buf := make([]byte, 64*1024)
	var sent int64
	for {
		if err := ctx.Err(); err != nil {
			return err
		}
		n, rerr := f.Read(buf)
		if n > 0 {
			_ = dataConn.SetWriteDeadline(time.Now().Add(30 * time.Second))
			if _, werr := dataConn.Write(buf[:n]); werr != nil {
				return werr
			}
			sent += int64(n)
			if onProgress != nil {
				onProgress(sent, total)
			}
		}
		if rerr == io.EOF {
			break
		}
		if rerr != nil {
			return rerr
		}
	}
	if err := dataConn.Close(); err != nil {
		return err
	}
	code, msg, err = c.readResp()
	if err != nil {
		return err
	}
	if code != 226 && code != 250 {
		return fmt.Errorf("upload %s did not complete (%d %s)", remoteName, code, msg)
	}
	return nil
}

func deployFTP(ctx context.Context, rawAddr, vpkPath, isoPath string, skipISO bool, rep *Reporter) error {
	addr, err := normalizeVitaAddr(rawAddr)
	if err != nil {
		return err
	}
	vpkStat, err := os.Stat(vpkPath)
	if err != nil {
		return userErrorf("I cannot read %s: %v.", vpkPath, err)
	}
	var isoStat os.FileInfo
	if !skipISO && isoPath != "" {
		if isoStat, err = os.Stat(isoPath); err != nil {
			return userErrorf("I cannot read %s: %v.", isoPath, err)
		}
	}

	rep.Note("      connecting to VitaShell FTP at %s ...", addr)
	c, err := dialVitaFTP(ctx, addr)
	if err != nil {
		return err
	}
	defer c.Close()

	// Move to ux0: (VitaShell ftpvita accepts /ux0: and ux0:).
	if err := c.cwd("/ux0:"); err != nil {
		if err2 := c.cwd("ux0:"); err2 != nil {
			return userErrorf("VitaShell FTP could not open ux0: (%v).", err)
		}
	}

	// Determine whether the ISO is already on the Vita with the exact same size.
	needISO := false
	isoName := ""
	if isoStat != nil {
		isoName = filepath.Base(isoPath)
		needISO = true
	}

	totalBytes := vpkStat.Size()
	// Check existing ISO before computing total progress bar size.
	if needISO {
		if err := c.ensureDir("data"); err == nil {
			if err := c.ensureDir("infected"); err == nil {
				if rsz, ok := c.remoteSize(isoName); ok && rsz == isoStat.Size() {
					needISO = false
					rep.Note("      ux0:/data/infected/%s is already on your Vita (skipping upload)", isoName)
				}
			}
		}
		// Return to ux0: root for the VPK upload.
		if err := c.cwd("/ux0:"); err != nil {
			_ = c.cwd("ux0:")
		}
	}
	if needISO {
		totalBytes += isoStat.Size()
	}

	scaleProgress := func(doneBytes int64) {
		if totalBytes <= 0 {
			return
		}
		if totalBytes < 1024 {
			rep.Progress(int(doneBytes), int(totalBytes))
			return
		}
		rep.Progress(int(doneBytes/1024), int(totalBytes/1024))
	}

	vpkName := filepath.Base(vpkPath)
	rep.Note("      uploading %s (%.1f MB) -> ux0:/%s", vpkName, float64(vpkStat.Size())/1048576.0, vpkName)
	if err := c.uploadFile(ctx, vpkPath, vpkName, func(done, _ int64) {
		scaleProgress(done)
	}); err != nil {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		return userErrorf("Uploading %s to VitaShell FTP failed: %v.", vpkName, err)
	}

	if needISO {
		if err := c.ensureDir("data"); err != nil {
			return userErrorf("Could not open ux0:/data on your Vita: %v.", err)
		}
		if err := c.ensureDir("infected"); err != nil {
			return userErrorf("Could not create ux0:/data/infected on your Vita: %v.", err)
		}
		rep.Note("      uploading %s (%.1f MB) -> ux0:/data/infected/%s", isoName, float64(isoStat.Size())/1048576.0, isoName)
		base := vpkStat.Size()
		if err := c.uploadFile(ctx, isoPath, isoName, func(done, _ int64) {
			scaleProgress(base + done)
		}); err != nil {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			return userErrorf("Uploading %s to VitaShell FTP failed: %v.", isoName, err)
		}
	}
	scaleProgress(totalBytes)
	rep.Note("      Sent to Vita! In VitaShell, select ux0:/%s and press X to install.", vpkName)
	return nil
}

// ---------------------------------------------------------------------------------------------------- VitaShell USB

func copyFileWithProgress(ctx context.Context, src, dst string, onProgress func(done int64)) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
		return err
	}
	tmp := dst + ".tmp"
	out, err := os.Create(tmp)
	if err != nil {
		return err
	}
	ok := false
	defer func() {
		out.Close()
		if !ok {
			os.Remove(tmp)
		}
	}()
	buf := make([]byte, 256*1024)
	var copied int64
	for {
		if err := ctx.Err(); err != nil {
			return err
		}
		n, rerr := in.Read(buf)
		if n > 0 {
			if _, werr := out.Write(buf[:n]); werr != nil {
				return werr
			}
			copied += int64(n)
			if onProgress != nil {
				onProgress(copied)
			}
		}
		if rerr == io.EOF {
			break
		}
		if rerr != nil {
			return rerr
		}
	}
	if err := out.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmp, dst); err != nil {
		return err
	}
	ok = true
	return nil
}

func deployUSB(ctx context.Context, usbDir, vpkPath, isoPath string, skipISO bool, rep *Reporter) error {
	st, err := os.Stat(usbDir)
	if err != nil || !st.IsDir() {
		return userErrorf("I cannot find the Vita USB folder %s. Connect your Vita in VitaShell USB mode (press SELECT) and try again.", usbDir)
	}
	vpkStat, err := os.Stat(vpkPath)
	if err != nil {
		return userErrorf("I cannot read %s: %v.", vpkPath, err)
	}
	var isoStat os.FileInfo
	needISO := false
	isoName := ""
	isoDst := ""
	if !skipISO && isoPath != "" {
		if isoStat, err = os.Stat(isoPath); err != nil {
			return userErrorf("I cannot read %s: %v.", isoPath, err)
		}
		isoName = filepath.Base(isoPath)
		isoDst = filepath.Join(usbDir, "data", "infected", isoName)
		if existing, serr := os.Stat(isoDst); serr == nil && existing.Size() == isoStat.Size() {
			rep.Note("      %s is already on your Vita USB drive (skipping copy)", isoName)
		} else {
			needISO = true
		}
	}

	totalBytes := vpkStat.Size()
	if needISO {
		totalBytes += isoStat.Size()
	}
	scaleProgress := func(doneBytes int64) {
		if totalBytes <= 0 {
			return
		}
		if totalBytes < 1024 {
			rep.Progress(int(doneBytes), int(totalBytes))
			return
		}
		rep.Progress(int(doneBytes/1024), int(totalBytes/1024))
	}

	vpkName := filepath.Base(vpkPath)
	vpkDst := filepath.Join(usbDir, vpkName)
	rep.Note("      copying %s (%.1f MB) -> %s", vpkName, float64(vpkStat.Size())/1048576.0, vpkDst)
	if err := copyFileWithProgress(ctx, vpkPath, vpkDst, func(done int64) {
		scaleProgress(done)
	}); err != nil {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		return userErrorf("Copying %s to %s failed: %v.", vpkName, usbDir, err)
	}
	if needISO {
		rep.Note("      copying %s (%.1f MB) -> %s", isoName, float64(isoStat.Size())/1048576.0, isoDst)
		base := vpkStat.Size()
		if err := copyFileWithProgress(ctx, isoPath, isoDst, func(done int64) {
			scaleProgress(base + done)
		}); err != nil {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			return userErrorf("Copying %s to %s failed: %v.", isoName, isoDst, err)
		}
	}
	scaleProgress(totalBytes)
	rep.Note("      Copied to Vita! Disconnect USB, then in VitaShell select ux0:/%s and press X to install.", vpkName)
	return nil
}
