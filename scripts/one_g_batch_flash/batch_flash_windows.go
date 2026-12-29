//go:build windows

// Starts the portable copy of the ONE-G USB batch flasher.
package main

import (
	"bytes"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"unsafe"
)

const bundlePrefix = "ONE-G-USB-Batch/"

// Set by the single-file build to unpack its bundled runtime and firmware.
var extractBundle func(string) error

func runApplication() error {
	executable, err := os.Executable()
	if err != nil {
		return err
	}
	root := filepath.Dir(executable)
	if extractBundle != nil {
		root, err = os.MkdirTemp("", "one-g-usb-batch-")
		if err != nil {
			return fmt.Errorf("无法创建临时目录：%w", err)
		}
		defer os.RemoveAll(root)
		if err := extractBundle(root); err != nil {
			return fmt.Errorf("无法展开内置运行环境：%w", err)
		}
	}

	var stderr bytes.Buffer
	python := filepath.Join(root, "runtime", "python.exe")
	script := filepath.Join(root, "batch_flash.py")
	command := exec.Command(python, "-X", "utf8", "-B", script)
	command.Dir = root
	command.Stderr = &stderr
	command.SysProcAttr = &syscall.SysProcAttr{CreationFlags: 0x08000000} // CREATE_NO_WINDOW
	if err := command.Run(); err != nil {
		return fmt.Errorf("%w\n%s", err, stderr.String())
	}
	return nil
}

func main() {
	if err := runApplication(); err != nil {
		title, _ := syscall.UTF16PtrFromString("ONE-G USB 批量烧录")
		message, _ := syscall.UTF16PtrFromString("启动失败。\n\n" + err.Error())
		dialog := syscall.NewLazyDLL("user32.dll").NewProc("MessageBoxW")
		dialog.Call(0, uintptr(unsafe.Pointer(message)), uintptr(unsafe.Pointer(title)), 0x10)
		os.Exit(1)
	}
}
