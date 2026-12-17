/* SPDX-License-Identifier: MIT
 *
 * Copyright (C) 2026 Davide De Rosa. All Rights Reserved.
 */

package main

// #include "include/wg_go/active_io.h"
import "C"

import (
	"unsafe"

	"golang.zx2c4.com/wireguard/conn"
	"golang.zx2c4.com/wireguard/device"
)

func init() {
}

//export wgTurnOnWithTun
func wgTurnOnWithTun(settings *C.char, callbacks *C.wg_active_io, loggerFn unsafe.Pointer, profile *C.char) int32 {
	logger := newDeviceLogger(loggerFn, C.GoString(profile))
	tun, err := wgCreateTun(callbacks)
	if err != nil {
		logger.Errorf("Unable to attach to Partout TUN: %v", err)
		return -1
	}
	logger.Verbosef("Attaching to interface")
	dev := device.NewDevice(tun, conn.NewStdNetBind(), logger)
	err = dev.IpcSet(C.GoString(settings))
	if err != nil {
		logger.Errorf("Unable to set IPC settings: %v", err)
		dev.Close()
		return -1
	}
	handle := wgTurnOnDevice(settings, dev, logger)
	if handle < 0 {
		dev.Close()
	}
	return handle
}
