package main

import (
	"archive/zip"
	"bytes"
	"compress/flate"
	"errors"
	"image"
	"image/color"
	"image/draw"
	"image/png"
	"io"
	"math"
	"os"
	"sort"

	"github.com/CBOC-Vita-Lab/infected-vita/builder/psp"
)

const liveAreaTemplateXML = `<?xml version="1.0" encoding="utf-8"?>
<livearea style="psmobile" format-ver="01.00" content-rev="1">
	<livearea-background>
		<image>bg.png</image>
	</livearea-background>
	<gate>
		<startup-image>startup.png</startup-image>
	</gate>
	<frame id="frame1">
		<liveitem>
			<image>logo0.png</image>
		</liveitem>
	</frame>
</livearea>
`

// applyDiscLiveAreaToVPK extracts ICON0.PNG and/or PIC1.PNG from isoPath and, if present,
// composes 8-bit indexed PNG LiveArea assets and updates vpkPath in place. If the ISO has
// neither image, it returns (false, nil) so the kit's fallback art remains intact.
func applyDiscLiveAreaToVPK(vpkPath, isoPath string) (bool, error) {
	if isoPath == "" || vpkPath == "" {
		return false, nil
	}
	assets, err := composeLiveAreaFromISO(isoPath)
	if err != nil {
		return false, err
	}
	if len(assets) == 0 {
		return false, nil
	}
	if err := replaceVPKEntries(vpkPath, assets); err != nil {
		return false, err
	}
	return true, nil
}

// composeLiveAreaFromISO reads PSP_GAME/ICON0.PNG and PSP_GAME/PIC1.PNG from isoPath and
// builds Vita-compatible 8-bit indexed PNG (color-type 3) LiveArea assets. Returns nil, nil
// if neither disc image exists or decodes cleanly (triggering fallback to kit art).
func composeLiveAreaFromISO(isoPath string) (map[string][]byte, error) {
	f, err := os.Open(isoPath)
	if err != nil {
		return nil, nil
	}
	defer f.Close()

	var iconImg, pic1Img *image.NRGBA
	if raw, rerr := psp.ReadFileFrom(f, "PSP_GAME/ICON0.PNG"); rerr == nil && len(raw) > 0 {
		if dec, derr := png.Decode(bytes.NewReader(raw)); derr == nil {
			iconImg = toNRGBA(dec)
		}
	}
	if raw, rerr := psp.ReadFileFrom(f, "PSP_GAME/PIC1.PNG"); rerr == nil && len(raw) > 0 {
		if dec, derr := png.Decode(bytes.NewReader(raw)); derr == nil {
			pic1Img = toNRGBA(dec)
		}
	}
	if iconImg == nil && pic1Img == nil {
		return nil, nil
	}
	if iconImg == nil {
		iconImg = pic1Img
	}
	if pic1Img == nil {
		pic1Img = iconImg
	}

	assets := make(map[string][]byte, 6)
	var encErr error
	encode := func(rel string, pal *image.Paletted) {
		if encErr != nil {
			return
		}
		var buf bytes.Buffer
		enc := png.Encoder{CompressionLevel: png.BestCompression}
		if err := enc.Encode(&buf, pal); err != nil {
			encErr = err
			return
		}
		assets[rel] = buf.Bytes()
	}

	encode("sce_sys/icon0.png", quantizeOpaque(buildIcon0(iconImg)))
	encode("sce_sys/pic0.png", quantizeOpaque(resizeCoverNRGBA(pic1Img, 960, 544)))
	encode("sce_sys/livearea/contents/bg.png", quantizeOpaque(buildBg(pic1Img)))
	encode("sce_sys/livearea/contents/logo0.png", quantizeOpaque(buildLogo0(iconImg)))
	encode("sce_sys/livearea/contents/startup.png", quantizeStartupAlpha(buildStartup(iconImg)))
	if encErr != nil {
		return nil, encErr
	}
	assets["sce_sys/livearea/contents/template.xml"] = []byte(liveAreaTemplateXML)
	return assets, nil
}

// buildIcon0 composes the 128x128 Home bubble icon with all primary icon content
// strictly inside the circular-safe radius r <= 54 px around (64, 64).
func buildIcon0(icon *image.NRGBA) *image.NRGBA {
	const w, h = 128, 128
	canvas := boxBlurNRGBA(resizeCoverNRGBA(icon, w, h), 5)
	applyRadialVignette(canvas, 0.35, 0.90)

	// Fit ICON0 inside 92x51 centered at (64, 64): corner radius = hypot(46, 25.5) = 52.6 px <= 54 px.
	fg := resizeFitNRGBA(icon, 92, 51)
	fw, fh := fg.Bounds().Dx(), fg.Bounds().Dy()
	ox := (w - fw) / 2
	oy := (h - fh) / 2

	drawSoftShadow(canvas, ox, oy, fw, fh, 5, 165)
	blitFeatheredInsideCircle(canvas, fg, ox, oy, 64.0, 64.0, 54.0, 3.0)
	return canvas
}

func buildBg(pic1 *image.NRGBA) *image.NRGBA {
	bg := resizeCoverNRGBA(pic1, 840, 500)
	scaleBrightness(bg, 0.80)
	applyRadialVignette(bg, 0.72, 1.0)
	return bg
}

func buildLogo0(icon *image.NRGBA) *image.NRGBA {
	const w, h = 438, 181
	card := boxBlurNRGBA(resizeStretchNRGBA(icon, w, h), 14)
	scaleBrightness(card, 0.78)
	fg := resizeFitNRGBA(icon, 412, 164)
	ox := (w - fg.Bounds().Dx()) / 2
	oy := (h - fg.Bounds().Dy()) / 2
	drawSoftShadow(card, ox, oy, fg.Bounds().Dx(), fg.Bounds().Dy(), 6, 170)
	draw.Draw(card, image.Rect(ox, oy, ox+fg.Bounds().Dx(), oy+fg.Bounds().Dy()), fg, image.Point{}, draw.Over)
	return card
}

// buildStartup composes the 280x158 gate button with rounded transparent corners (for tRNS alpha).
func buildStartup(icon *image.NRGBA) *image.NRGBA {
	const w, h = 280, 158
	gate := image.NewNRGBA(image.Rect(0, 0, w, h))

	// Draw rounded dark plate [3..276] x [3..154] with corner radius 16 px and soft alpha edge.
	const margin = 3.0
	const rad = 16.0
	inner := resizeFitNRGBA(icon, w-16, h-16)
	ix := (w - inner.Bounds().Dx()) / 2
	iy := (h - inner.Bounds().Dy()) / 2

	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			sd := roundedRectSDF(float64(x)+0.5, float64(y)+0.5, margin, margin, float64(w)-margin, float64(h)-margin, rad)
			if sd > 1.5 {
				continue // fully transparent outside
			}
			// Alpha ramp across the 1.5 px border for clean tRNS antialiasing
			var alpha uint8 = 255
			if sd > -0.5 {
				t := 1.0 - (sd+0.5)/2.0
				if t < 0 {
					t = 0
				} else if t > 1 {
					t = 1
				}
				alpha = uint8(math.Round(t * 255.0))
			}

			c := color.NRGBA{R: 12, G: 10, B: 12, A: alpha}
			if sd > -2.5 && sd <= 0.5 {
				// Subtle crimson gate frame border
				c = color.NRGBA{R: 150, G: 28, B: 24, A: alpha}
			} else if x >= ix && x < ix+inner.Bounds().Dx() && y >= iy && y < iy+inner.Bounds().Dy() {
				p := inner.NRGBAAt(x-ix, y-iy)
				if p.A > 0 {
					a := float64(p.A) / 255.0
					c.R = uint8(float64(c.R)*(1-a) + float64(p.R)*a)
					c.G = uint8(float64(c.G)*(1-a) + float64(p.G)*a)
					c.B = uint8(float64(c.B)*(1-a) + float64(p.B)*a)
				}
			}
			gate.SetNRGBA(x, y, c)
		}
	}
	return gate
}

func roundedRectSDF(px, py, x0, y0, x1, y1, r float64) float64 {
	cx := (x0 + x1) * 0.5
	cy := (y0 + y1) * 0.5
	hx := (x1-x0)*0.5 - r
	hy := (y1-y0)*0.5 - r
	dx := math.Abs(px-cx) - hx
	dy := math.Abs(py-cy) - hy
	ox := math.Max(dx, 0)
	oy := math.Max(dy, 0)
	return math.Hypot(ox, oy) + math.Min(math.Max(dx, dy), 0) - r
}

// ---------------------------------------------------------------------------------------------------- image ops

func toNRGBA(src image.Image) *image.NRGBA {
	if n, ok := src.(*image.NRGBA); ok && n.Bounds().Min == (image.Point{}) {
		return n
	}
	b := src.Bounds()
	dst := image.NewNRGBA(image.Rect(0, 0, b.Dx(), b.Dy()))
	draw.Draw(dst, dst.Bounds(), src, b.Min, draw.Src)
	return dst
}

func resizeCoverNRGBA(src *image.NRGBA, dstW, dstH int) *image.NRGBA {
	sw, sh := src.Bounds().Dx(), src.Bounds().Dy()
	scale := math.Max(float64(dstW)/float64(sw), float64(dstH)/float64(sh))
	scaledW := int(math.Max(float64(dstW), math.Round(float64(sw)*scale)))
	scaledH := int(math.Max(float64(dstH), math.Round(float64(sh)*scale)))
	big := resizeStretchNRGBA(src, scaledW, scaledH)
	x0 := (scaledW - dstW) / 2
	y0 := (scaledH - dstH) / 2
	out := image.NewNRGBA(image.Rect(0, 0, dstW, dstH))
	draw.Draw(out, out.Bounds(), big, image.Pt(x0, y0), draw.Src)
	return out
}

func resizeFitNRGBA(src *image.NRGBA, maxW, maxH int) *image.NRGBA {
	sw, sh := src.Bounds().Dx(), src.Bounds().Dy()
	scale := math.Min(float64(maxW)/float64(sw), float64(maxH)/float64(sh))
	nw := int(math.Max(1, math.Round(float64(sw)*scale)))
	nh := int(math.Max(1, math.Round(float64(sh)*scale)))
	return resizeStretchNRGBA(src, nw, nh)
}

func resizeStretchNRGBA(src *image.NRGBA, dstW, dstH int) *image.NRGBA {
	sw, sh := src.Bounds().Dx(), src.Bounds().Dy()
	dst := image.NewNRGBA(image.Rect(0, 0, dstW, dstH))
	if sw <= 0 || sh <= 0 {
		return dst
	}
	for y := 0; y < dstH; y++ {
		sy := (float64(y)+0.5)*float64(sh)/float64(dstH) - 0.5
		y0 := int(math.Floor(sy))
		fy := sy - float64(y0)
		if y0 < 0 {
			y0, fy = 0, 0
		}
		y1 := y0 + 1
		if y1 >= sh {
			y1 = sh - 1
		}
		if y0 >= sh {
			y0 = sh - 1
		}
		for x := 0; x < dstW; x++ {
			sx := (float64(x)+0.5)*float64(sw)/float64(dstW) - 0.5
			x0 := int(math.Floor(sx))
			fx := sx - float64(x0)
			if x0 < 0 {
				x0, fx = 0, 0
			}
			x1 := x0 + 1
			if x1 >= sw {
				x1 = sw - 1
			}
			if x0 >= sw {
				x0 = sw - 1
			}

			c00 := src.NRGBAAt(x0, y0)
			c10 := src.NRGBAAt(x1, y0)
			c01 := src.NRGBAAt(x0, y1)
			c11 := src.NRGBAAt(x1, y1)

			w00 := (1 - fx) * (1 - fy)
			w10 := fx * (1 - fy)
			w01 := (1 - fx) * fy
			w11 := fx * fy

			a := float64(c00.A)*w00 + float64(c10.A)*w10 + float64(c01.A)*w01 + float64(c11.A)*w11
			if a < 1.0 {
				dst.SetNRGBA(x, y, color.NRGBA{})
				continue
			}
			r := (float64(c00.R)*float64(c00.A)*w00 + float64(c10.R)*float64(c10.A)*w10 +
				float64(c01.R)*float64(c01.A)*w01 + float64(c11.R)*float64(c11.A)*w11) / a
			g := (float64(c00.G)*float64(c00.A)*w00 + float64(c10.G)*float64(c10.A)*w10 +
				float64(c01.G)*float64(c01.A)*w01 + float64(c11.G)*float64(c11.A)*w11) / a
			b := (float64(c00.B)*float64(c00.A)*w00 + float64(c10.B)*float64(c10.A)*w10 +
				float64(c01.B)*float64(c01.A)*w01 + float64(c11.B)*float64(c11.A)*w11) / a
			dst.SetNRGBA(x, y, color.NRGBA{
				R: clampU8(math.Round(r)),
				G: clampU8(math.Round(g)),
				B: clampU8(math.Round(b)),
				A: clampU8(math.Round(a)),
			})
		}
	}
	return dst
}

func boxBlurNRGBA(src *image.NRGBA, radius int) *image.NRGBA {
	if radius <= 0 {
		return src
	}
	w, h := src.Bounds().Dx(), src.Bounds().Dy()
	tmp := image.NewNRGBA(image.Rect(0, 0, w, h))
	out := image.NewNRGBA(image.Rect(0, 0, w, h))

	// Horizontal pass
	for y := 0; y < h; y++ {
		var sr, sg, sb, sa, cnt int
		for x := -radius; x < w+radius; x++ {
			if addX := x + radius; addX < w {
				c := src.NRGBAAt(addX, y)
				sr += int(c.R)
				sg += int(c.G)
				sb += int(c.B)
				sa += int(c.A)
				cnt++
			}
			if remX := x - radius - 1; remX >= 0 {
				c := src.NRGBAAt(remX, y)
				sr -= int(c.R)
				sg -= int(c.G)
				sb -= int(c.B)
				sa -= int(c.A)
				cnt--
			}
			if x >= 0 && x < w && cnt > 0 {
				tmp.SetNRGBA(x, y, color.NRGBA{
					R: uint8(sr / cnt), G: uint8(sg / cnt), B: uint8(sb / cnt), A: uint8(sa / cnt),
				})
			}
		}
	}
	// Vertical pass
	for x := 0; x < w; x++ {
		var sr, sg, sb, sa, cnt int
		for y := -radius; y < h+radius; y++ {
			if addY := y + radius; addY < h {
				c := tmp.NRGBAAt(x, addY)
				sr += int(c.R)
				sg += int(c.G)
				sb += int(c.B)
				sa += int(c.A)
				cnt++
			}
			if remY := y - radius - 1; remY >= 0 {
				c := tmp.NRGBAAt(x, remY)
				sr -= int(c.R)
				sg -= int(c.G)
				sb -= int(c.B)
				sa -= int(c.A)
				cnt--
			}
			if y >= 0 && y < h && cnt > 0 {
				out.SetNRGBA(x, y, color.NRGBA{
					R: uint8(sr / cnt), G: uint8(sg / cnt), B: uint8(sb / cnt), A: uint8(sa / cnt),
				})
			}
		}
	}
	return out
}

func scaleBrightness(im *image.NRGBA, factor float64) {
	w, h := im.Bounds().Dx(), im.Bounds().Dy()
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			c := im.NRGBAAt(x, y)
			c.R = clampU8(math.Round(float64(c.R) * factor))
			c.G = clampU8(math.Round(float64(c.G) * factor))
			c.B = clampU8(math.Round(float64(c.B) * factor))
			im.SetNRGBA(x, y, c)
		}
	}
}

func applyRadialVignette(im *image.NRGBA, edgeBrightness, centerBrightness float64) {
	w, h := im.Bounds().Dx(), im.Bounds().Dy()
	cx, cy := float64(w)*0.5, float64(h)*0.5
	maxR := math.Hypot(cx, cy)
	if maxR <= 0 {
		return
	}
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			t := math.Hypot(float64(x)-cx, float64(y)-cy) / maxR
			if t > 1 {
				t = 1
			}
			f := centerBrightness + (edgeBrightness-centerBrightness)*(t*t)
			c := im.NRGBAAt(x, y)
			c.R = clampU8(math.Round(float64(c.R) * f))
			c.G = clampU8(math.Round(float64(c.G) * f))
			c.B = clampU8(math.Round(float64(c.B) * f))
			im.SetNRGBA(x, y, c)
		}
	}
}

func drawSoftShadow(dst *image.NRGBA, x0, y0, rw, rh, pad int, maxAlpha uint8) {
	w, h := dst.Bounds().Dx(), dst.Bounds().Dy()
	for y := y0 - pad; y < y0+rh+pad; y++ {
		if y < 0 || y >= h {
			continue
		}
		for x := x0 - pad; x < x0+rw+pad; x++ {
			if x < 0 || x >= w {
				continue
			}
			dx := 0
			if x < x0 {
				dx = x0 - x
			} else if x >= x0+rw {
				dx = x - (x0 + rw - 1)
			}
			dy := 0
			if y < y0 {
				dy = y0 - y
			} else if y >= y0+rh {
				dy = y - (y0 + rh - 1)
			}
			d := math.Hypot(float64(dx), float64(dy))
			if d > float64(pad) {
				continue
			}
			a := (1.0 - d/float64(pad+1)) * (float64(maxAlpha) / 255.0)
			c := dst.NRGBAAt(x, y)
			c.R = clampU8(math.Round(float64(c.R) * (1 - a)))
			c.G = clampU8(math.Round(float64(c.G) * (1 - a)))
			c.B = clampU8(math.Round(float64(c.B) * (1 - a)))
			dst.SetNRGBA(x, y, c)
		}
	}
}

func blitFeatheredInsideCircle(dst, fg *image.NRGBA, ox, oy int, cx, cy, maxR, feather float64) {
	fw, fh := fg.Bounds().Dx(), fg.Bounds().Dy()
	dw, dh := dst.Bounds().Dx(), dst.Bounds().Dy()
	for y := 0; y < fh; y++ {
		dy := oy + y
		if dy < 0 || dy >= dh {
			continue
		}
		for x := 0; x < fw; x++ {
			dx := ox + x
			if dx < 0 || dx >= dw {
				continue
			}
			dist := math.Hypot(float64(dx)+0.5-cx, float64(dy)+0.5-cy)
			if dist > maxR {
				continue
			}
			alpha := float64(fg.NRGBAAt(x, y).A) / 255.0
			// Soft edge feather near rectangle border
			edge := math.Min(math.Min(float64(x+1), float64(fw-x)), math.Min(float64(y+1), float64(fh-y)))
			if edge < feather {
				alpha *= edge / feather
			}
			if alpha <= 0 {
				continue
			}
			s := fg.NRGBAAt(x, y)
			d := dst.NRGBAAt(dx, dy)
			d.R = clampU8(math.Round(float64(d.R)*(1-alpha) + float64(s.R)*alpha))
			d.G = clampU8(math.Round(float64(d.G)*(1-alpha) + float64(s.G)*alpha))
			d.B = clampU8(math.Round(float64(d.B)*(1-alpha) + float64(s.B)*alpha))
			d.A = 255
			dst.SetNRGBA(dx, dy, d)
		}
	}
}

func clampU8(v float64) uint8 {
	if v <= 0 {
		return 0
	}
	if v >= 255 {
		return 255
	}
	return uint8(v)
}

// ---------------------------------------------------------------------------------------------------- median-cut 8-bit quantizer

type mcBin struct {
	rSum, gSum, bSum uint64
	count            uint32
	r, g, b          uint8
}

type mcBox struct {
	bins                   []mcBin
	minR, maxR             uint8
	minG, maxG             uint8
	minB, maxB             uint8
	totalCount             uint64
}

func (b *mcBox) recompute() {
	b.minR, b.minG, b.minB = 255, 255, 255
	b.maxR, b.maxG, b.maxB = 0, 0, 0
	b.totalCount = 0
	for _, bin := range b.bins {
		if bin.r < b.minR {
			b.minR = bin.r
		}
		if bin.r > b.maxR {
			b.maxR = bin.r
		}
		if bin.g < b.minG {
			b.minG = bin.g
		}
		if bin.g > b.maxG {
			b.maxG = bin.g
		}
		if bin.b < b.minB {
			b.minB = bin.b
		}
		if bin.b > b.maxB {
			b.maxB = bin.b
		}
		b.totalCount += uint64(bin.count)
	}
}

func (b *mcBox) span() int {
	dr := int(b.maxR) - int(b.minR)
	dg := int(b.maxG) - int(b.minG)
	db := int(b.maxB) - int(b.minB)
	if dr >= dg && dr >= db {
		return dr
	}
	if dg >= db {
		return dg
	}
	return db
}

func (b *mcBox) averageColor() color.NRGBA {
	var sr, sg, sb, cnt uint64
	for _, bin := range b.bins {
		sr += bin.rSum
		sg += bin.gSum
		sb += bin.bSum
		cnt += uint64(bin.count)
	}
	if cnt == 0 {
		return color.NRGBA{A: 255}
	}
	return color.NRGBA{
		R: uint8(sr / cnt),
		G: uint8(sg / cnt),
		B: uint8(sb / cnt),
		A: 255,
	}
}

func buildMedianCutPalette(src *image.NRGBA, maxColors int, minAlpha uint8) color.Palette {
	var hist [32768]mcBin
	w, h := src.Bounds().Dx(), src.Bounds().Dy()
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			c := src.NRGBAAt(x, y)
			if c.A < minAlpha {
				continue
			}
			key := ((int(c.R) >> 3) << 10) | ((int(c.G) >> 3) << 5) | (int(c.B) >> 3)
			b := &hist[key]
			b.rSum += uint64(c.R)
			b.gSum += uint64(c.G)
			b.bSum += uint64(c.B)
			b.count++
		}
	}
	bins := make([]mcBin, 0, 2048)
	for i := range hist {
		if hist[i].count == 0 {
			continue
		}
		b := hist[i]
		b.r = uint8(b.rSum / uint64(b.count))
		b.g = uint8(b.gSum / uint64(b.count))
		b.b = uint8(b.bSum / uint64(b.count))
		bins = append(bins, b)
	}
	if len(bins) == 0 {
		bins = append(bins, mcBin{count: 1})
	}

	root := mcBox{bins: bins}
	root.recompute()
	boxes := []mcBox{root}

	for len(boxes) < maxColors {
		bestIdx := -1
		bestScore := uint64(0)
		for i := range boxes {
			if len(boxes[i].bins) < 2 {
				continue
			}
			score := uint64(boxes[i].span()) * boxes[i].totalCount
			if score == 0 {
				score = uint64(len(boxes[i].bins))
			}
			if score > bestScore {
				bestScore = score
				bestIdx = i
			}
		}
		if bestIdx < 0 {
			break
		}
		bx := boxes[bestIdx]
		dr := int(bx.maxR) - int(bx.minR)
		dg := int(bx.maxG) - int(bx.minG)
		db := int(bx.maxB) - int(bx.minB)
		sort.Slice(bx.bins, func(i, j int) bool {
			if dr >= dg && dr >= db {
				return bx.bins[i].r < bx.bins[j].r
			}
			if dg >= db {
				return bx.bins[i].g < bx.bins[j].g
			}
			return bx.bins[i].b < bx.bins[j].b
		})
		half := bx.totalCount / 2
		var acc uint64
		split := 1
		for split < len(bx.bins)-1 {
			acc += uint64(bx.bins[split-1].count)
			if acc >= half {
				break
			}
			split++
		}
		left := mcBox{bins: bx.bins[:split]}
		right := mcBox{bins: bx.bins[split:]}
		left.recompute()
		right.recompute()
		boxes[bestIdx] = left
		boxes = append(boxes, right)
	}

	pal := make(color.Palette, 0, maxColors)
	for i := range boxes {
		pal = append(pal, boxes[i].averageColor())
	}
	return pal
}

// quantizeOpaque converts an opaque NRGBA image into an 8-bit indexed *image.Paletted
// (17..256 palette entries, all A=255 -> PNG color-type 3 bit-depth 8 without tRNS).
func quantizeOpaque(src *image.NRGBA) *image.Paletted {
	pal := buildMedianCutPalette(src, 256, 0)
	// Vita requires 8-bit indexed PNGs; Go's image/png writes <8bpp when len(Palette) <= 16.
	for len(pal) < 17 {
		pal = append(pal, color.NRGBA{A: 255})
	}

	w, h := src.Bounds().Dx(), src.Bounds().Dy()
	out := image.NewPaletted(image.Rect(0, 0, w, h), pal)

	var lut [32768]int16
	for i := range lut {
		lut[i] = -1
	}
	palRGB := make([][3]int, len(pal))
	for i, c := range pal {
		nc := c.(color.NRGBA)
		palRGB[i] = [3]int{int(nc.R), int(nc.G), int(nc.B)}
	}
	nearest := func(r, g, b int) uint8 {
		if r < 0 {
			r = 0
		} else if r > 255 {
			r = 255
		}
		if g < 0 {
			g = 0
		} else if g > 255 {
			g = 255
		}
		if b < 0 {
			b = 0
		} else if b > 255 {
			b = 255
		}
		key := ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3)
		if idx := lut[key]; idx >= 0 {
			return uint8(idx)
		}
		best := 0
		bestD := 1 << 30
		for i, pc := range palRGB {
			dr := r - pc[0]
			dg := g - pc[1]
			db := b - pc[2]
			d := dr*dr + dg*dg + db*db
			if d < bestD {
				bestD = d
				best = i
			}
		}
		lut[key] = int16(best)
		return uint8(best)
	}

	// Floyd-Steinberg error diffusion in 2 rows
	curErr := make([][3]int, w+2)
	nxtErr := make([][3]int, w+2)
	for y := 0; y < h; y++ {
		for i := range nxtErr {
			nxtErr[i] = [3]int{}
		}
		for x := 0; x < w; x++ {
			c := src.NRGBAAt(x, y)
			r := int(c.R) + curErr[x+1][0]/16
			g := int(c.G) + curErr[x+1][1]/16
			b := int(c.B) + curErr[x+1][2]/16
			idx := nearest(r, g, b)
			out.SetColorIndex(x, y, idx)
			pc := palRGB[idx]
			er := clampErr(r - pc[0])
			eg := clampErr(g - pc[1])
			eb := clampErr(b - pc[2])
			curErr[x+2][0] += er * 7
			curErr[x+2][1] += eg * 7
			curErr[x+2][2] += eb * 7
			nxtErr[x][0] += er * 3
			nxtErr[x][1] += eg * 3
			nxtErr[x][2] += eb * 3
			nxtErr[x+1][0] += er * 5
			nxtErr[x+1][1] += eg * 5
			nxtErr[x+1][2] += eb * 5
			nxtErr[x+2][0] += er
			nxtErr[x+2][1] += eg
			nxtErr[x+2][2] += eb
		}
		curErr, nxtErr = nxtErr, curErr
	}
	return out
}

// quantizeStartupAlpha encodes startup.png as an 8-bit indexed *image.Paletted with tRNS alpha:
// index 0 is transparent (0,0,0,0), indices 1..7 are semi-transparent antialiased border ramps,
// and indices 8..255 are opaque median-cut colors.
func quantizeStartupAlpha(src *image.NRGBA) *image.Paletted {
	pal := make(color.Palette, 0, 256)
	pal = append(pal, color.NRGBA{R: 0, G: 0, B: 0, A: 0})
	for i := 1; i <= 7; i++ {
		pal = append(pal, color.NRGBA{R: 150, G: 28, B: 24, A: uint8(i * 32)})
	}
	opaquePal := buildMedianCutPalette(src, 248, 224)
	pal = append(pal, opaquePal...)
	for len(pal) < 17 {
		pal = append(pal, color.NRGBA{A: 255})
	}

	opaqueStart := 8
	palRGB := make([][3]int, len(pal)-opaqueStart)
	for i := opaqueStart; i < len(pal); i++ {
		nc := pal[i].(color.NRGBA)
		palRGB[i-opaqueStart] = [3]int{int(nc.R), int(nc.G), int(nc.B)}
	}
	var lut [32768]int16
	for i := range lut {
		lut[i] = -1
	}
	nearestOpaque := func(r, g, b uint8) uint8 {
		key := ((int(r) >> 3) << 10) | ((int(g) >> 3) << 5) | (int(b) >> 3)
		if idx := lut[key]; idx >= 0 {
			return uint8(idx)
		}
		best := opaqueStart
		bestD := 1 << 30
		for i, pc := range palRGB {
			dr := int(r) - pc[0]
			dg := int(g) - pc[1]
			db := int(b) - pc[2]
			d := dr*dr + dg*dg + db*db
			if d < bestD {
				bestD = d
				best = opaqueStart + i
			}
		}
		lut[key] = int16(best)
		return uint8(best)
	}

	w, h := src.Bounds().Dx(), src.Bounds().Dy()
	out := image.NewPaletted(image.Rect(0, 0, w, h), pal)
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			c := src.NRGBAAt(x, y)
			switch {
			case c.A < 16:
				out.SetColorIndex(x, y, 0)
			case c.A < 224:
				lvl := int((int(c.A) + 16) / 32)
				if lvl < 1 {
					lvl = 1
				} else if lvl > 7 {
					lvl = 7
				}
				out.SetColorIndex(x, y, uint8(lvl))
			default:
				out.SetColorIndex(x, y, nearestOpaque(c.R, c.G, c.B))
			}
		}
	}
	return out
}

func clampErr(e int) int {
	if e < -64 {
		return -64
	}
	if e > 64 {
		return 64
	}
	return e
}

// ---------------------------------------------------------------------------------------------------- VPK zip updater

func replaceVPKEntries(vpkPath string, replacements map[string][]byte) error {
	zr, err := zip.OpenReader(vpkPath)
	if err != nil {
		return err
	}
	tmp := vpkPath + ".tmp"
	outFile, err := os.Create(tmp)
	if err != nil {
		zr.Close()
		return err
	}
	ok := false
	defer func() {
		outFile.Close()
		if !ok {
			os.Remove(tmp)
		}
	}()

	zw := zip.NewWriter(outFile)
	zw.RegisterCompressor(zip.Deflate, func(w io.Writer) (io.WriteCloser, error) {
		return flate.NewWriter(w, flate.BestCompression)
	})

	written := make(map[string]bool, len(replacements))
	for _, f := range zr.File {
		if data, has := replacements[f.Name]; has {
			if err := writeVPKElem(zw, f.Name, data); err != nil {
				zr.Close()
				return err
			}
			written[f.Name] = true
			continue
		}
		if err := zw.Copy(f); err != nil {
			zr.Close()
			return err
		}
	}
	zr.Close()

	// Append any replacement entries that weren't already in the VPK, in deterministic sorted order.
	var extra []string
	for name := range replacements {
		if !written[name] {
			extra = append(extra, name)
		}
	}
	sort.Strings(extra)
	for _, name := range extra {
		if err := writeVPKElem(zw, name, replacements[name]); err != nil {
			return err
		}
	}

	if err := zw.Close(); err != nil {
		return err
	}
	if err := outFile.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmp, vpkPath); err != nil {
		return err
	}
	ok = true
	return nil
}

func writeVPKElem(zw *zip.Writer, name string, data []byte) error {
	if len(data) == 0 {
		return errors.New("empty VPK entry: " + name)
	}
	h := &zip.FileHeader{Name: name, Method: zip.Deflate}
	h.SetMode(0o644)
	h.ModifiedDate = (2026-1980)<<9 | 1<<5 | 1
	h.ModifiedTime = 0
	w, err := zw.CreateHeader(h)
	if err != nil {
		return err
	}
	_, err = io.Copy(w, bytes.NewReader(data))
	return err
}
