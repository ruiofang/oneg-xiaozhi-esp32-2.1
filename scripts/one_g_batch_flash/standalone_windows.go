//go:build windows

package main

import (
	"archive/zip"
	"bytes"
	_ "embed"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
)

//go:embed portable.zip
var portableZip []byte

func init() {
	extractBundle = unpackPortableZip
}

func unpackPortableZip(root string) error {
	reader, err := zip.NewReader(bytes.NewReader(portableZip), int64(len(portableZip)))
	if err != nil {
		return err
	}
	for _, entry := range reader.File {
		name, ok := strings.CutPrefix(entry.Name, "ONE-G-USB-Batch/")
		if !ok {
			return fmt.Errorf("工具包路径无效：%s", entry.Name)
		}
		if name == "" || name == "ONE-G-USB-Batch.exe" {
			continue
		}
		path := filepath.FromSlash(name)
		if !filepath.IsLocal(path) {
			return fmt.Errorf("工具包路径无效：%s", entry.Name)
		}
		destination := filepath.Join(root, path)
		if entry.FileInfo().IsDir() {
			if err := os.MkdirAll(destination, 0700); err != nil {
				return err
			}
			continue
		}
		if !entry.Mode().IsRegular() {
			return fmt.Errorf("工具包文件类型无效：%s", entry.Name)
		}
		if err := extractFile(entry, destination); err != nil {
			return err
		}
	}
	return nil
}

func extractFile(entry *zip.File, destination string) error {
	if err := os.MkdirAll(filepath.Dir(destination), 0700); err != nil {
		return err
	}
	input, err := entry.Open()
	if err != nil {
		return err
	}
	defer input.Close()
	output, err := os.OpenFile(destination, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
	if err != nil {
		return err
	}
	_, copyErr := io.Copy(output, input)
	closeErr := output.Close()
	if copyErr != nil {
		return copyErr
	}
	return closeErr
}
