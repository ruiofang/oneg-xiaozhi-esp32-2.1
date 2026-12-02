//go:build windows

// Launcher for the portable Windows package. The runtime lives beside the app.
package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"unsafe"
)

func main() {
	executable, err := os.Executable()
	if err == nil {
		root := filepath.Dir(executable)
		program := filepath.Join(root, "runtime", "pythonw.exe")
		script := filepath.Join(root, "app", "eye_gif_desktop.py")
		command := exec.Command(program, script)
		command.Dir = root
		err = command.Run()
	}
	if err != nil {
		title, _ := syscall.UTF16PtrFromString("ONE-G 猫眼 GIF")
		message, _ := syscall.UTF16PtrFromString("应用未能启动或正常退出，请确认已完整解压工具包。\n" + err.Error())
		dialog := syscall.NewLazyDLL("user32.dll").NewProc("MessageBoxW")
		dialog.Call(0, uintptr(unsafe.Pointer(message)), uintptr(unsafe.Pointer(title)), 0x10)
	}
}
