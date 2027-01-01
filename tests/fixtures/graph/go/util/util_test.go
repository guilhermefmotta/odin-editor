package util

import "testing"

func TestClean(t *testing.T) {
	if Clean(" a ") != "a" {
		t.Fatal("bad")
	}
}
