package util

import "strings"

// Clean trims a name.
func Clean(s string) string {
	return strings.TrimSpace(s)
}

type Store struct {
	items []string
}

func (s *Store) Add(item string) {
	s.items = append(s.items, Clean(item))
}
