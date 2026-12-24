package cli

import (
	"context"
	"errors"
	"fmt"
	"hash/fnv"
	"math/rand/v2"
	"slices"
	"strconv"
	"strings"
)

type propertyOptions struct {
	only   bool
	cases  int
	seed   *uint64
	replay string
}

func (p *propertyOptions) option(name, value string) error {
	switch name {
	case "--cases":
		n, err := strconv.Atoi(value)
		if err != nil || n < 1 || n > 1000000 {
			return errors.New("--cases must be between 1 and 1000000")
		}
		p.cases = n
	case "--seed":
		n, err := strconv.ParseUint(value, 10, 64)
		if err != nil {
			return errors.New("--seed requires an unsigned 64-bit integer")
		}
		p.seed = &n
	case "--replay":
		p.replay = value
	}
	return nil
}

// Delete chunks before reducing magnitudes. Every accepted step must
// reproduce the original failure. Non-monotone predicates may have other,
// smaller witnesses, so report the result as a reduction, not a minimum.
func shrinkSample(s sample, types []inputType, fails func(sample) bool) sample {
	s = slices.Clone(s)
	budget := 192
	for i, t := range types {
		try := func(words []uint64) bool {
			if budget == 0 {
				return false
			}
			budget--
			old := s[i]
			s[i] = words
			if fails(s) {
				return true
			}
			s[i] = old
			return false
		}
		if t.vector {
			for size := len(s[i]); size > 0 && budget > 0; size /= 2 {
				for start := 0; start+size <= len(s[i]) && budget > 0; {
					shorter := slices.Delete(slices.Clone(s[i]), start, start+size)
					if !try(shorter) {
						start += size
					}
				}
			}
		}
		for j, v := range s[i] {
			if v == 0 || budget == 0 {
				continue
			}
			negative := t.negative(v)
			test := func(magnitude uint64) bool {
				words := slices.Clone(s[i])
				if negative {
					magnitude = (-magnitude) & t.mask()
				}
				words[j] = magnitude
				return try(words)
			}
			if test(0) {
				continue
			}
			high := v
			if negative {
				high = (-v) & t.mask()
			}
			// Probe one explicitly before searching between passing and
			// failing magnitudes. This leaves budget for other parameters.
			if high <= 1 || test(1) {
				continue
			}
			for low := uint64(1); high-low > 1 && budget > 0; {
				mid := low + (high-low)/2
				if test(mid) {
					high = mid
				} else {
					low = mid
				}
			}
		}
	}
	return s
}

func runProperty(ctx context.Context, p propertyOptions, file string, entry testCase, executable string) result {
	types := make([]inputType, len(entry.Parameters))
	for i, param := range entry.Parameters {
		typ, err := parseInputType(param.Type)
		if err != nil {
			return result{code: 2, err: err.Error() + "\n"}
		}
		types[i] = typ
	}
	run := func(s sample) result { return capture(ctx, executable, s.argv(types)...) }
	if p.replay != "" {
		s, err := parseSample(p.replay, types)
		if err != nil {
			return result{code: 2, err: "invalid replay: " + err.Error() + "\n"}
		}
		r := run(s)
		if r.code == 77 {
			return result{code: 1, err: "replay input does not satisfy @requires\n"}
		}
		r.out = "replay " + s.json(types) + "\n" + r.out
		return r
	}
	seed := rand.Uint64()
	if p.seed != nil {
		seed = *p.seed
	}
	h := fnv.New64a()
	h.Write([]byte(entry.Name))
	rng := rand.New(rand.NewPCG(seed, h.Sum64()))
	if p.cases == 0 {
		p.cases = 100
	}
	accepted, skipped := 0, 0
	for n := 0; accepted < p.cases; n++ {
		if ctx.Err() != nil {
			return result{code: 1}
		}
		s := generateSample(rng, types, n)
		first := run(s)
		if first.code == 77 {
			skipped++
			if skipped >= max(100, 10*p.cases) {
				return result{code: 1, err: fmt.Sprintf("insufficient inputs satisfying @requires: %d accepted, %d discarded, seed %d\n", accepted, skipped, seed)}
			}
			continue
		}
		if first.code == 0 {
			accepted++
			continue
		}
		if ctx.Err() != nil {
			first.err += fmt.Sprintf("interrupted at case %d, seed %d, input %s\n", n+1, seed, s.json(types))
			return first
		}
		// Recheck before shrinking. In particular, an overflow or a different
		// assertion must not replace the error we originally observed.
		best := first
		matches := func(candidate sample) bool {
			if ctx.Err() != nil {
				return false
			}
			r := run(candidate)
			if ctx.Err() != nil || r.code != first.code || r.err != first.err {
				return false
			}
			best = r
			return true
		}
		input := s.json(types)
		summary := fmt.Sprintf("case %d, seed %d, input %s\n", n+1, seed, input)
		if matches(s) {
			s = shrinkSample(s, types, matches)
			input = s.json(types)
			summary += "counterexample " + input + "\n"
		} else {
			summary += "failure did not repeat; keeping the original input\n"
		}
		// Parameter names and JSON are constrained by discovery and the
		// supported primitive types. Quote the file path for a POSIX shell.
		path := "'" + strings.ReplaceAll(file, "'", "'\\''") + "'"
		best.err = summary + fmt.Sprintf("replay: hiss test %s --function %s --replay '%s'\n", path, entry.Name, input) + best.err
		return best
	}
	summary := fmt.Sprintf("%d cases, seed %d", accepted, seed)
	if skipped > 0 {
		summary += fmt.Sprintf(", %d discarded by @requires", skipped)
	}
	return result{out: summary + "\n"}
}
