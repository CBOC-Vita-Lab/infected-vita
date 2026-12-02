// Command infected-build turns a player's Infected (PSP) disc image into infected.vpk for the PS Vita, using the builder kit
// that sits next to it (see builder/README.md).
//
//	infected-build [--out DIR] [--jobs N] [--work DIR] [--progress] [--keep] Infected.iso
package main

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"os/signal"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
)

const version = "1.2"

const usageText = `Usage: infected-build [options] Infected.iso
       infected-build --vita IP[:PORT] infected.vpk

Builds infected.vpk, the Infected package for the PS Vita, from your own Infected disc image
(the US version, ULUS-10054). The builder kit must be in the same folder as this program.

Options:
  --out DIR         where to put infected.vpk (default: the folder of the .iso)
  --vita IP[:PORT]  send infected.vpk (and the .iso if missing) straight to VitaShell FTP (default port: 1337)
  --usb DIR         copy infected.vpk (and the .iso if missing) straight to a VitaShell USB drive
  --skip-iso        with --vita or --usb, only transfer infected.vpk (skip copying the .iso)
  --fast            skip LTO for a ~3x faster build (default full LTO gives the highest FPS on Vita)
  --jobs N          how many compiler processes to run at once (default: as many as the CPUs and free memory allow)
  --work DIR        folder for the temporary files (default: a new folder in the temporary folder; about 700 MB are needed)
  --progress        print machine-readable progress lines (@step, @progress, @done) instead of text for people
  --keep            keep the temporary files (build log, objects, eboot.bin) when finished
  --gen DIR         skip the disc: build from C++ that was already generated (lean_*.cpp, lean_table.cpp, lean_decls.h in DIR)
  --kit DIR         use the builder kit in DIR (default: the folder of this program)
  --verify          check every kit file against its checksum first
  --version         print the version
`

// cliOptions are Options plus the flags that are not about the build.
type cliOptions struct {
	Options
	Progress bool
	Help     bool
	Version  bool
}

// parseArgs reads the command line (without the program name). Options and the disc image may come in any order.
func parseArgs(args []string) (cliOptions, error) {
	var o cliOptions
	var files []string
	value := func(i *int, name, inline string, hasInline bool) (string, error) {
		if hasInline {
			return inline, nil
		}
		if *i+1 >= len(args) {
			return "", userErrorf("The option %s needs a value.", name)
		}
		*i++
		return args[*i], nil
	}
	for i := 0; i < len(args); i++ {
		a := args[i]
		if a == "--" {
			files = append(files, args[i+1:]...)
			break
		}
		if !strings.HasPrefix(a, "-") || a == "-" {
			files = append(files, a)
			continue
		}
		name, inline, hasInline := strings.TrimLeft(a, "-"), "", false
		if k := strings.IndexByte(name, '='); k >= 0 {
			name, inline, hasInline = name[:k], name[k+1:], true
		}
		switch name {
		case "out", "o":
			v, err := value(&i, a, inline, hasInline)
			if err != nil {
				return o, err
			}
			o.OutDir = v
		case "work":
			v, err := value(&i, a, inline, hasInline)
			if err != nil {
				return o, err
			}
			o.WorkDir = v
		case "kit":
			v, err := value(&i, a, inline, hasInline)
			if err != nil {
				return o, err
			}
			o.KitDir = v
		case "gen":
			v, err := value(&i, a, inline, hasInline)
			if err != nil {
				return o, err
			}
			o.GenDir = v
		case "jobs", "j":
			v, err := value(&i, a, inline, hasInline)
			if err != nil {
				return o, err
			}
			n, err := strconv.Atoi(v)
			if err != nil || n < 1 || n > 256 {
				return o, userErrorf("The option --jobs needs a number from 1 up, not %q.", v)
			}
			o.Jobs = n
		case "vita":
			v, err := value(&i, a, inline, hasInline)
			if err != nil {
				return o, err
			}
			o.VitaAddr = v
		case "usb":
			v, err := value(&i, a, inline, hasInline)
			if err != nil {
				return o, err
			}
			o.USBDir = v
		case "skip-iso":
			o.SkipISO = true
		case "fast":
			o.Fast = true
		case "progress":
			o.Progress = true
		case "keep":
			o.Keep = true
		case "verify":
			o.Verify = true
		case "help", "h", "?":
			o.Help = true
		case "version":
			o.Version = true
		default:
			return o, userErrorf("Unknown option %s.", a)
		}
	}
	if len(files) > 1 {
		return o, userErrorf("Give one disc image, not %d.", len(files))
	}
	if len(files) == 1 {
		o.ISO = files[0]
	}
	if o.VitaAddr != "" && o.USBDir != "" {
		return o, userErrorf("Use either --vita (Wi-Fi FTP) or --usb (USB folder), not both.")
	}
	return o, nil
}

func main() { os.Exit(realMain(os.Args, os.Stdin, os.Stdout, os.Stderr)) }

func realMain(argv []string, stdin io.Reader, stdout, stderr io.Writer) int {
	if os.Getenv(makeModeEnv) == "1" {
		// started by GCC's lto-wrapper as `make` (runner.go childEnv, make.go)
		return runMake(argv[1:], stdout, stderr, os.Getenv)
	}
	args := argv[1:]
	interactive := false
	if len(args) == 0 {
		// started by a double-click: ask for the disc image
		if f, ok := stdin.(*os.File); !ok || !isTerminal(f) {
			fmt.Fprint(stderr, usageText)
			return 2
		}
		interactive = true
		iso, err := askForDisc(stdin, stdout)
		if err != nil {
			fmt.Fprintln(stderr, err)
			return pause(stdin, stdout, interactive, 1)
		}
		args = []string{iso}
	}
	o, err := parseArgs(args)
	if err != nil {
		fmt.Fprintln(stderr, strings.TrimSuffix(err.Error(), " Try --help.")+" Try --help.")
		return pause(stdin, stdout, interactive, 2)
	}
	switch {
	case o.Help:
		fmt.Fprint(stdout, usageText)
		return 0
	case o.Version:
		fmt.Fprintln(stdout, "infected-build", version)
		return 0
	case o.ISO == "" && o.GenDir == "":
		fmt.Fprint(stderr, usageText)
		return 2
	}
	self, err := os.Executable()
	if err == nil {
		if r, rerr := filepath.EvalSymlinks(self); rerr == nil {
			self = r
		}
	} else {
		self = argv[0]
	}
	code, vpkPath := runBuild(o, self, stdout, stderr)
	if code == 0 && interactive && o.VitaAddr == "" && o.USBDir == "" && vpkPath != "" {
		offerInteractiveDeploy(stdin, stdout, stderr, vpkPath, o.ISO)
	}
	return pause(stdin, stdout, interactive, code)
}

func offerInteractiveDeploy(stdin io.Reader, stdout, stderr io.Writer, vpkPath, isoPath string) {
	fmt.Fprintln(stdout, "\nWant to send it straight to your Vita now?")
	fmt.Fprintln(stdout, "  - Wi-Fi (VitaShell FTP): open VitaShell, press SELECT, and type the IP (e.g. 192.168.1.50)")
	fmt.Fprintln(stdout, "  - USB (VitaShell USB):   drag your Vita's USB drive folder here")
	fmt.Fprint(stdout, "  - Or press Enter to finish: ")
	line, err := bufio.NewReader(stdin).ReadString('\n')
	if err != nil && strings.TrimSpace(line) == "" {
		return
	}
	target := cleanDroppedPath(line)
	if target == "" {
		return
	}
	tty := false
	if f, ok := stdout.(*os.File); ok {
		tty = isTerminal(f)
	}
	rep := NewReporter(stdout, false, tty, 1)
	rep.Step("Sending to your PS Vita")
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	var derr error
	if looksLikeVitaAddr(target) {
		derr = deployFTP(ctx, target, vpkPath, isoPath, false, rep)
	} else {
		derr = deployUSB(ctx, target, vpkPath, isoPath, false, rep)
	}
	if derr != nil {
		rep.Abort()
		fmt.Fprintln(stderr, derr)
		return
	}
	rep.Abort()
	fmt.Fprintln(stdout, "Transfer finished.")
}

// pause keeps a window that was opened by a double-click on screen until Enter is pressed.
func pause(stdin io.Reader, stdout io.Writer, interactive bool, code int) int {
	if interactive {
		fmt.Fprint(stdout, "\nPress Enter to close.")
		bufio.NewReader(stdin).ReadString('\n')
	}
	return code
}

// askForDisc prompts for the disc image and returns the path typed or dropped onto the window.
func askForDisc(stdin io.Reader, stdout io.Writer) (string, error) {
	fmt.Fprint(stdout, "Drag your Infected .iso onto this window and press Enter: ")
	line, err := bufio.NewReader(stdin).ReadString('\n')
	if err != nil && line == "" {
		return "", errors.New("No disc image given.")
	}
	p := cleanDroppedPath(line)
	if p == "" {
		return "", errors.New("No disc image given.")
	}
	return p, nil
}

// cleanDroppedPath removes the spaces and quotes a terminal puts around a dragged file name ("C:\My Games\Infected.iso", 'x y.iso',
// x\ y.iso).
func cleanDroppedPath(s string) string {
	s = strings.TrimSpace(s)
	if len(s) >= 2 && (s[0] == '"' && s[len(s)-1] == '"' || s[0] == '\'' && s[len(s)-1] == '\'') {
		s = s[1 : len(s)-1]
	}
	if filepath.Separator == '/' {
		s = strings.ReplaceAll(s, `\ `, " ")
	}
	return strings.TrimSpace(s)
}

// runBuild runs the build (or direct VPK deploy) with signal handling and prints the outcome. It returns the exit status and VPK path.
func runBuild(o cliOptions, self string, stdout, stderr io.Writer) (int, string) {
	killChildrenWithMe()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	sig := make(chan os.Signal, 2)
	signal.Notify(sig, os.Interrupt, syscall.SIGTERM)
	defer signal.Stop(sig)

	tty := false
	if f, ok := stdout.(*os.File); ok {
		tty = isTerminal(f)
	}
	deployOnly := o.GenDir == "" && strings.EqualFold(filepath.Ext(o.ISO), ".vpk")
	if deployOnly && o.VitaAddr == "" && o.USBDir == "" {
		fmt.Fprintln(stderr, "To send an existing .vpk to your Vita, pass --vita IP or --usb DIR.")
		return 2, ""
	}
	steps := stepCount
	if deployOnly {
		steps = 1
	} else {
		if o.GenDir != "" {
			steps-- // no disc to read, no translation: one step takes their place
		}
		if o.VitaAddr != "" || o.USBDir != "" {
			steps++
		}
	}
	rep := NewReporter(stdout, o.Progress, tty, steps)
	b := &Builder{Opt: o.Options, Rep: rep, Self: self}
	if !o.Progress {
		fmt.Fprintf(stdout, "Infected builder %s\n", version)
	}
	type result struct {
		vpk string
		err error
	}
	done := make(chan result, 1)
	go func() {
		var vpk string
		var err error
		if deployOnly {
			vpk, err = filepath.Abs(o.ISO)
		} else {
			vpk, err = b.Run(ctx)
			if err == nil && o.ISO != "" && vpk != "" {
				if updated, lerr := applyDiscLiveAreaToVPK(vpk, o.ISO); lerr != nil {
					err = userErrorf("Composing LiveArea bubble art failed: %v.", lerr)
				} else if updated {
					rep.Note("      LiveArea bubble art composed from %s", filepath.Base(o.ISO))
				}
			}
		}
		if err == nil && (o.VitaAddr != "" || o.USBDir != "") {
			rep.Step("Sending to your PS Vita")
			isoForDeploy := o.ISO
			if deployOnly || o.GenDir != "" {
				isoForDeploy = ""
			}
			if o.VitaAddr != "" {
				err = deployFTP(ctx, o.VitaAddr, vpk, isoForDeploy, o.SkipISO, rep)
			} else {
				err = deployUSB(ctx, o.USBDir, vpk, isoForDeploy, o.SkipISO, rep)
			}
		}
		done <- result{vpk, err}
	}()
	var res result
	select {
	case res = <-done:
	case <-sig:
		cancel()
		select {
		case res = <-done:
		case <-time.After(10 * time.Second):
		}
		rep.Abort()
		fmt.Fprintln(stderr, "Cancelled.")
		return 130, ""
	}
	if res.err != nil {
		rep.Abort()
		if errors.Is(res.err, context.Canceled) {
			fmt.Fprintln(stderr, "Cancelled.")
			return 130, ""
		}
		msg := strings.ReplaceAll(res.err.Error(), " Details: {log}", "")
		fmt.Fprintln(stderr, msg)
		return 1, ""
	}
	rep.Done(res.vpk)
	return 0, res.vpk
}
