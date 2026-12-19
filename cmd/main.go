package main

import (
	"os"

	"github.com/my/project/internal"
)

func main() {
	_, _ = os.Stdout.WriteString(os.Args[0] + " " + internal.Version + "\n")
}
