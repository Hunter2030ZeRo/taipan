//go:build !linux

package cli

import (
	"context"
	"errors"
)

func lockBuild(context.Context, string) (func(), error) {
	return nil, errors.New("native executable builds currently require Linux")
}
