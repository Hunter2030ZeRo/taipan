package cli

import (
	"math/rand/v2"
	"slices"
	"testing"
)

func TestPropertyOptions(t *testing.T) {
	for _, args := range [][]string{
		{"run", "--property"}, {"test", "--cases", "0"}, {"test", "--seed", "-1"},
		{"test", "--replay", "[1]"}, {"test", "--function", "f", "--seed", "0", "--replay", "[1]"},
		{"check", "--cases", "5"}, {"test", "--cases", "1000001"},
	} {
		if _, err := parse(append(args, "x.tp")); err == nil {
			t.Fatalf("accepted %v", args)
		}
	}
	o, err := parse([]string{"test", "--property", "--seed=0", "--cases=32", "x.tp"})
	if err != nil || !o.property.only || o.property.cases != 32 || *o.property.seed != 0 {
		t.Fatal(o, err)
	}
}

func TestPropertyWire(t *testing.T) {
	types := []inputType{}
	for _, name := range []string{"i64", "u64", "bool", "Vec[i8]", "Vec[bool]", "usize", "isize"} {
		typ, err := parseInputType(name)
		if err != nil {
			t.Fatal(err)
		}
		types = append(types, typ)
	}
	input := "[-9223372036854775808,18446744073709551615,true,[-128,0,127],[],0,-1]"
	s, err := parseSample(input, types)
	if err != nil || s.json(types) != input {
		t.Fatal(s, err)
	}
	if !slices.Equal(s.argv(types), []string{"8000000000000000", "ffffffffffffffff", "01", "80007f", "", "0000000000000000", "ffffffffffffffff"}) {
		t.Fatal(s.argv(types))
	}
	for _, bad := range []string{"null", "[0]", "[[128]]", "[[-129]]", "[null]", "[[true]]", "[[1.0]]", "[[1],2]", "[[1]] extra"} {
		if _, err := parseSample(bad, types[3:4]); err == nil {
			t.Fatalf("accepted %s", bad)
		}
	}
}

func TestPropertyGeneration(t *testing.T) {
	types := []inputType{{width: 8, signed: true}, {width: 64, vector: true}, {width: 1}}
	a, b := rand.New(rand.NewPCG(42, 1)), rand.New(rand.NewPCG(42, 1))
	for n := 0; n < 100; n++ {
		s := generateSample(a, types, n)
		if s.json(types) != generateSample(b, types, n).json(types) {
			t.Fatal("seed not reproducible")
		}
		decoded, err := parseSample(s.json(types), types)
		if err != nil || !slices.Equal(decoded.argv(types), s.argv(types)) {
			t.Fatal(s, err)
		}
	}
}

func TestPropertyReduction(t *testing.T) {
	types := []inputType{{width: 8, signed: true, vector: true}, {width: 64}, {width: 1}}
	s := sample{{1, 128, 100, 2}, {^uint64(0)}, {1}}
	reduced := shrinkSample(s, types, func(args sample) bool {
		if args[1][0] < 42 {
			return false
		}
		for _, v := range args[0] {
			if int8(v) <= -5 {
				return true
			}
		}
		return false
	})
	if reduced.json(types) != "[[-5],42,false]" || s.json(types) != "[[1,-128,100,2],18446744073709551615,true]" {
		t.Fatal(reduced, s)
	}
}
