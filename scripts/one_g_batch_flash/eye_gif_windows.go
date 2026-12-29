//go:build windows

// Build alone for the portable folder, or with standalone_windows.go for one EXE.
package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"unsafe"
)

const bundlePrefix = "ONE-G-GIF/"

var extractBundle func(string) error

func launch() error {
	executable, err := os.Executable()
	if err != nil {
		return err
	}
	root := filepath.Dir(executable)
	if extractBundle != nil {
		root, err = os.MkdirTemp("", "one-g-gif-")
		if err != nil {
			return err
		}
		defer os.RemoveAll(root)
		if err := extractBundle(root); err != nil {
			return err
		}
	}
	program := filepath.Join(root, "runtime", "pythonw.exe")
	script := filepath.Join(root, "app", "eye_gif_desktop.py")
	command := exec.Command(program, append([]string{"-X", "utf8", "-B", script}, os.Args[1:]...)...)
	command.Dir = root
	return command.Run()
}

func main() {
	if err := launch(); err != nil {
		title, _ := syscall.UTF16PtrFromString("ONE-G 猫眼 GIF")
		message, _ := syscall.UTF16PtrFromString("程序启动或运行失败，请检查临时目录空间。\n" + err.Error())
		dialog := syscall.NewLazyDLL("user32.dll").NewProc("MessageBoxW")
		dialog.Call(0, uintptr(unsafe.Pointer(message)), uintptr(unsafe.Pointer(title)), 0x10)
		os.Exit(1)
	}
}
