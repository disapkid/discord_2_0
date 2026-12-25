package server_test

import (
	"go/parser"
	"go/token"
	"io/fs"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
)

func TestServerLayerBoundaries(t *testing.T) {
	forbiddenDomain := []string{
		"doscord/server/internal/application",
		"doscord/server/internal/infrastructure",
		"net/http",
		"database/sql",
		"os",
		"modernc.org/",
		"github.com/gorilla/",
	}
	forbiddenApplication := []string{
		"doscord/server/internal/infrastructure",
		"net/http",
		"database/sql",
		"os",
		"modernc.org/",
		"github.com/gorilla/",
	}

	fset := token.NewFileSet()
	err := filepath.WalkDir("internal", func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if d.IsDir() || !strings.HasSuffix(path, ".go") || strings.HasSuffix(path, "_test.go") {
			return nil
		}
		norm := filepath.ToSlash(path)
		var forbidden []string
		switch {
		case strings.HasPrefix(norm, "internal/domain/"):
			forbidden = forbiddenDomain
		case strings.HasPrefix(norm, "internal/application/"):
			forbidden = forbiddenApplication
		default:
			return nil
		}
		file, err := parser.ParseFile(fset, path, nil, parser.ImportsOnly)
		if err != nil {
			t.Fatalf("parse %s: %v", path, err)
		}
		for _, imp := range file.Imports {
			pkg, _ := strconv.Unquote(imp.Path.Value)
			for _, bad := range forbidden {
				if pkg == bad || strings.HasPrefix(pkg, bad) {
					t.Errorf("%s must not import %q", norm, pkg)
				}
			}
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
}
