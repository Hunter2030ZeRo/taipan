package cli

import (
	"encoding/json"
	"fmt"
	"math/rand/v2"
	"strconv"
	"strings"
)

type propertyParameter struct {
	Name string `json:"name"`
	Type string `json:"type"`
}

type inputType struct {
	width          int
	signed, vector bool
}

func parseInputType(name string) (inputType, error) {
	t := inputType{vector: strings.HasPrefix(name, "Vec[") && strings.HasSuffix(name, "]")}
	if t.vector {
		name = name[4 : len(name)-1]
	}
	if name == "bool" {
		t.width = 1
		return t, nil
	}
	switch name {
	case "u8", "i8", "u16", "i16", "u32", "i32", "u64", "i64":
		t.width, _ = strconv.Atoi(name[1:])
	case "usize", "isize":
		t.width = 64
	default:
		return t, fmt.Errorf("unsupported property input %q", name)
	}
	t.signed = name[0] == 'i'
	return t, nil
}

// A scalar is a single word, a vector has one word per element. Keep the
// exact fixed-width bits so u64 values never round-trip through a float.
type sample [][]uint64

func (t inputType) mask() uint64           { return (uint64(1) << t.width) - 1 }
func (t inputType) negative(v uint64) bool { return t.signed && v > t.mask()>>1 }
func (t inputType) display(v uint64) any {
	if t.width == 1 {
		return v != 0
	}
	if t.negative(v) {
		return int64(v | ^t.mask())
	}
	return v
}

func (s sample) json(types []inputType) string {
	args := make([]any, len(s))
	for i, words := range s {
		t := types[i]
		if !t.vector {
			args[i] = t.display(words[0])
			continue
		}
		values := make([]any, len(words))
		for j, x := range words {
			values[j] = t.display(x)
		}
		args[i] = values
	}
	data, _ := json.Marshal(args)
	return string(data)
}

// The test entrypoint accepts one fixed-width hex string per argument.
// No source generation, shell parsing or recompilation between cases.
func (s sample) argv(types []inputType) []string {
	args := make([]string, len(s))
	for i, words := range s {
		var b strings.Builder
		for _, v := range words {
			fmt.Fprintf(&b, "%0*x", max(2, types[i].width/4), v)
		}
		args[i] = b.String()
	}
	return args
}

func parseSample(text string, types []inputType) (sample, error) {
	var args []json.RawMessage
	if json.Unmarshal([]byte(text), &args) != nil || len(args) != len(types) {
		return nil, fmt.Errorf("expected a JSON array of %d arguments", len(types))
	}
	s := make(sample, len(types))
	for i, t := range types {
		items := []json.RawMessage{args[i]}
		if t.vector {
			items = nil
			if json.Unmarshal(args[i], &items) != nil || items == nil || len(items) > 1024 {
				return nil, fmt.Errorf("argument %d requires an array of at most 1024 elements", i+1)
			}
		}
		for _, item := range items {
			var bits uint64
			var err error
			switch {
			case t.width == 1:
				if string(item) == "true" {
					bits = 1
				} else if string(item) != "false" {
					return nil, fmt.Errorf("argument %d requires a boolean", i+1)
				}
			case t.signed:
				var v int64
				v, err = strconv.ParseInt(string(item), 10, t.width)
				bits = uint64(v) & t.mask()
			default:
				bits, err = strconv.ParseUint(string(item), 10, t.width)
			}
			if err != nil {
				return nil, fmt.Errorf("argument %d: %w", i+1, err)
			}
			s[i] = append(s[i], bits)
		}
	}
	return s, nil
}

func (t inputType) generate(rng *rand.Rand, n int) uint64 {
	mask := t.mask()
	if t.width == 1 {
		if n < 2 {
			return uint64(n)
		}
		return rng.Uint64() & 1
	}
	high := mask
	if t.signed {
		high >>= 1
	}
	edges := [...]uint64{0, 1, high, high - 1, mask, (high + 1) & mask, 2, (high + 2) & mask}
	if n < len(edges) {
		return edges[n]
	}
	switch rng.IntN(4) {
	case 0:
		return edges[rng.IntN(len(edges))]
	case 1:
		return uint64(rng.IntN(65)-32) & mask
	default:
		return rng.Uint64() & mask
	}
}

func generateSample(rng *rand.Rand, types []inputType, n int) sample {
	inputs := make(sample, len(types))
	for i, t := range types {
		count := 1
		if t.vector {
			if n < 5 {
				count = [...]int{0, 1, 2, 4, 5}[n]
			} else {
				count = rng.IntN(33)
			}
		}
		for j := 0; j < count; j++ {
			edge := n + j
			if n >= 4 && n < 8 && i%2 == 1 {
				edge = n - 4 + j
			}
			inputs[i] = append(inputs[i], t.generate(rng, edge))
		}
	}
	return inputs
}
