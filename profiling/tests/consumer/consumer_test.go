// Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0
package consumer

import (
	"bytes"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"testing"

	"github.com/DataDog/prof-correctness/analysis"
	"github.com/google/pprof/profile"
)

var fixtures = flag.String("fixtures", "", "directory containing the C-generated .pprof.zst fixtures")

func equal(t *testing.T, field string, got, want any) {
	t.Helper()
	if !reflect.DeepEqual(got, want) {
		t.Errorf("%s: got %#v, want %#v", field, got, want)
	}
}

func read(t *testing.T, name string) *profile.Profile {
	t.Helper()
	p, err := analysis.ReadPprofFile(filepath.Join(*fixtures, name+".pprof.zst"))
	if err != nil {
		t.Fatal(err)
	}
	if err := p.CheckValid(); err != nil {
		t.Fatal(err)
	}
	equal(t, "sample types", p.SampleType, []*profile.ValueType{{Type: "samples", Unit: "count"}, {Type: "cpu", Unit: "nanoseconds"}})
	equal(t, "period type", p.PeriodType, &profile.ValueType{Type: "samples", Unit: "count"})
	equal(t, "period", p.Period, int64(10))
	equal(t, "time", p.TimeNanos, int64(100))
	equal(t, "duration", p.DurationNanos, int64(100))
	return p
}

type labelCase struct {
	name    string
	strings map[string][]string
	numbers map[string][]int64
	units   []string
}

func labelCases() []labelCase {
	return []labelCase{
		{name: "missing"},
		{name: "empty string", strings: map[string][]string{"key": {""}}},
		{name: "unitless zero", numbers: map[string][]int64{"key": {0}}, units: []string{""}},
		{name: "empty-unit zero", numbers: map[string][]int64{"key": {0}}, units: []string{""}},
		{name: "unitful zero", numbers: map[string][]int64{"key": {0}}, units: []string{"bytes"}},
		{name: "positive", numbers: map[string][]int64{"key": {7}}, units: []string{""}},
		{name: "negative", numbers: map[string][]int64{"key": {-9}}, units: []string{"bytes"}},
		{name: "repeated mixed key", strings: map[string][]string{"key": {"", "text"}}, numbers: map[string][]int64{"key": {0, 5}}, units: []string{"", "bytes"}},
	}
}

func checkLabels(t *testing.T, s *profile.Sample, c labelCase) {
	t.Helper()
	if len(s.Label) != 0 || len(c.strings) != 0 {
		equal(t, c.name+" string labels (including presence)", s.Label, c.strings)
	}
	if len(s.NumLabel) != 0 || len(c.numbers) != 0 {
		equal(t, c.name+" numeric labels (including presence)", s.NumLabel, c.numbers)
	}
	for key, units := range s.NumUnit {
		if _, ok := c.numbers[key]; !ok {
			t.Errorf("unexpected units for key %q: %q", key, units)
		}
	}
	if c.units != nil {
		units := s.NumUnit["key"]
		if len(units) == 0 {
			units = make([]string, len(s.NumLabel["key"]))
		}
		equal(t, c.name+" numeric units", units, c.units)
	}
}

func checkSamples(t *testing.T, p *profile.Profile) {
	t.Helper()
	cases := labelCases()
	if len(p.Sample) != len(cases)+7 {
		t.Fatalf("sample count: got %d, want %d", len(p.Sample), len(cases)+7)
	}
	equal(t, "locations", len(p.Location), 0)
	equal(t, "mappings", len(p.Mapping), 0)
	for i, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			s := p.Sample[i]
			want := []int64{int64(i + 1), -10 * int64(i+1)}
			if i == 0 {
				want = []int64{21, 190}
			}
			equal(t, "values", s.Value, want)
			equal(t, "stack depth", len(s.Location), 0)
			if c.strings == nil {
				c.strings = map[string][]string{}
			}
			c.strings["case"] = []string{c.name}
			checkLabels(t, s, c)
		})
	}
	for i, timestamp := range []int64{0, 0, 42, 42} {
		t.Run(fmt.Sprintf("timestamp-%d", i), func(t *testing.T) {
			s := p.Sample[len(cases)+i]
			equal(t, "values", s.Value, []int64{100, 1000})
			equal(t, "stack depth", len(s.Location), 0)
			checkLabels(t, s, labelCase{name: "timestamp", numbers: map[string][]int64{"end_timestamp_ns": {timestamp}}})
			for key, units := range s.NumUnit {
				if key != "end_timestamp_ns" || (len(units) != 0 && !reflect.DeepEqual(units, []string{""})) {
					t.Errorf("timestamp units: got %v, want absent/empty text", s.NumUnit)
				}
			}
		})
	}
	for i, c := range []labelCase{
		{name: "missing"},
		{name: "empty", strings: map[string][]string{"key": {""}}},
		{name: "numeric zero", numbers: map[string][]int64{"key": {0}}, units: []string{""}},
	} {
		t.Run("independent sums/"+c.name, func(t *testing.T) {
			s := p.Sample[len(cases)+4+i]
			if c.strings == nil {
				c.strings = map[string][]string{}
			}
			c.strings["case"] = []string{"aggregation"}
			checkLabels(t, s, c)
			value := int64(3 * (i + 1))
			equal(t, "values", s.Value, []int64{value, 10 * value})
			equal(t, "stack depth", len(s.Location), 0)
		})
	}
}

func checkMappings(t *testing.T, p *profile.Profile) {
	t.Helper()
	names := []string{"none", "name", "file", "line", "full", "mixed", "dangling"}
	flags := [][3]bool{{}, {true, false, false}, {false, true, false}, {false, false, true}, {true, true, true}, {true, true, true}, {}}
	if len(p.Mapping) != 7 || len(p.Sample) != 6 || len(p.Location) != 7 {
		t.Fatalf("counts mappings/samples/locations: got %d/%d/%d, want 7/6/7", len(p.Mapping), len(p.Sample), len(p.Location))
	}
	for i, name := range names {
		t.Run(name, func(t *testing.T) {
			m := p.Mapping[i]
			equal(t, "file", m.File, name)
			equal(t, "build ID", m.BuildID, "build")
			equal(t, "start", m.Start, uint64(4096*(i+1)))
			equal(t, "limit", m.Limit, uint64(4096*(i+2)))
			equal(t, "offset", m.Offset, uint64(17))
			equal(t, "symbol flags (names/files/lines)", [3]bool{m.HasFunctions, m.HasFilenames, m.HasLineNumbers}, flags[i])
			equal(t, "inline flag", m.HasInlineFrames, false)
			if i == 6 {
				for _, l := range p.Location {
					if l.Mapping == m {
						t.Error("dangling mapping has a location")
					}
				}
				return
			}
			s := p.Sample[i]
			equal(t, "values", s.Value, []int64{int64(i + 1), 10 * int64(i+1)})
			checkLabels(t, s, labelCase{name: name})
			depth := 1
			if i == 5 {
				depth = 2
			}
			if len(s.Location) != depth {
				t.Fatalf("stack depth: got %d, want %d", len(s.Location), depth)
			}
			for j, l := range s.Location {
				if l.Mapping != m {
					t.Fatalf("location %d mapping: got %v, want %s", j, l.Mapping, name)
				}
				equal(t, "address", l.Address, m.Start+uint64(j)+1)
				if i == 0 || j == 1 {
					equal(t, "unsymbolized lines", len(l.Line), 0)
					continue
				}
				if len(l.Line) != 1 || l.Line[0].Function == nil {
					t.Fatalf("location %d: expected one supplied function/line, got %v", j, l.Line)
				}
				f := l.Line[0].Function
				wantName, wantFile, wantLine := "", "", int64(0)
				if i == 1 || i >= 4 {
					wantName = "supplied"
				}
				if i == 2 || i >= 4 {
					wantFile = "source.c"
				}
				if i >= 3 {
					wantLine = 31
				}
				equal(t, "function name", f.Name, wantName)
				equal(t, "system name", f.SystemName, "")
				equal(t, "source file", f.Filename, wantFile)
				equal(t, "start line", f.StartLine, int64(3))
				equal(t, "line", l.Line[0].Line, wantLine)
			}
		})
	}
}

func TestConsumer(t *testing.T) {
	if *fixtures == "" {
		t.Fatal("missing -fixtures: run the C fixture generator first")
	}
	for _, phase := range []string{"initial", "reset", "cleared"} {
		for _, variant := range []string{"base", "strings", "retry"} {
			for _, kind := range []string{"labels", "mappings"} {
				name := kind + "-" + phase + "-" + variant
				t.Run(name, func(t *testing.T) {
					p := read(t, name)
					if kind == "labels" {
						checkSamples(t, p)
					} else {
						checkMappings(t, p)
					}
				})
			}
		}
	}
}

func TestRewriteDiagnostic(t *testing.T) {
	p := read(t, "labels-initial-base")
	var buf bytes.Buffer
	if err := p.Write(&buf); err != nil {
		t.Fatal(err)
	}
	rewritten, err := profile.ParseData(buf.Bytes())
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(*fixtures, "rewritten.pprof.gz"), buf.Bytes(), 0644); err != nil {
		t.Fatal(err)
	}
	if len(rewritten.Sample) != len(p.Sample) {
		t.Fatalf("rewrite sample count: got %d, want %d", len(rewritten.Sample), len(p.Sample))
	}
	for i, before := range p.Sample {
		after := rewritten.Sample[i]
		if !reflect.DeepEqual(before.Label, after.Label) || !reflect.DeepEqual(before.NumLabel, after.NumLabel) {
			t.Logf("rewrite limitation, sample %d: strings %#v -> %#v; numbers %#v -> %#v", i, before.Label, after.Label, before.NumLabel, after.NumLabel)
		}
	}
}
