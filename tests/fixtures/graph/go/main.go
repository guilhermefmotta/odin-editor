package main

import (
	"fmt"

	"example.com/shop/util"
)

func main() {
	st := &util.Store{}
	st.Add(" x ")
	fmt.Println(util.Clean(" y "))
}
