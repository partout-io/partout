// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

package main

/*
#include "include/wg_go/active_io.h"

static inline int readPacket(wg_active_io *io, uint8_t *buf, size_t len) {
    return io->read(io->tun, buf, len);
}
static inline int writePacket(wg_active_io *io, const uint8_t *buf, size_t len) {
    return io->write(io->tun, buf, len);
}
static inline bool physicalInterfaces(wg_active_io *io, uint32_t *v4, uint32_t *v6) {
    return io->physical_interfaces(io->tun, v4, v6);
}
*/
import "C"

import (
	"io"
	"os"
	"sync"

	"golang.org/x/sys/windows"
	"golang.zx2c4.com/wireguard/device"
	"golang.zx2c4.com/wireguard/tun"
)

// Both Windows runtimes own the TUN and its read event. Only cancel belongs to Go.
type activeTun struct {
	callbacks      C.wg_active_io
	cancel         windows.Handle
	events         chan tun.Event
	reader, writer sync.Mutex
	closeOnce      sync.Once
}

func wgCreateTun(callbacks *C.wg_active_io) (*activeTun, error) {
	if callbacks == nil || callbacks.tun == nil || callbacks.read == nil || callbacks.write == nil ||
		callbacks.physical_interfaces == nil || callbacks.read_event == 0 || windows.Handle(callbacks.read_event) == windows.InvalidHandle {
		return nil, os.ErrInvalid
	}
	cancel, err := windows.CreateEvent(nil, 1, 0, nil)
	if err != nil {
		return nil, err
	}
	return &activeTun{callbacks: *callbacks, cancel: cancel, events: make(chan tun.Event)}, nil
}

func (*activeTun) File() *os.File             { return nil }
func (*activeTun) Name() (string, error)      { return "Partout", nil }
func (*activeTun) MTU() (int, error)          { return device.DefaultMTU, nil }
func (*activeTun) BatchSize() int             { return 1 }
func (t *activeTun) Events() <-chan tun.Event { return t.events }

func (t *activeTun) physicalInterfaces() (uint32, uint32) {
	var v4, v6 C.uint32_t
	if !C.physicalInterfaces(&t.callbacks, &v4, &v6) {
		return 0, 0
	}
	return uint32(v4), uint32(v6)
}

func (t *activeTun) Close() error {
	t.closeOnce.Do(func() {
		// Wake a blocked read before joining the two synchronous callbacks.
		windows.SetEvent(t.cancel)
		t.reader.Lock()
		defer t.reader.Unlock()
		t.writer.Lock()
		defer t.writer.Unlock()
		windows.CloseHandle(t.cancel)
		t.cancel = 0
		close(t.events)
	})
	return nil
}

func (t *activeTun) Read(bufs [][]byte, sizes []int, offset int) (int, error) {
	t.reader.Lock()
	defer t.reader.Unlock()
	if t.cancel == 0 {
		return 0, os.ErrClosed
	}
	if len(bufs) == 0 || len(sizes) == 0 || offset < 0 || offset >= len(bufs[0]) {
		return 0, io.ErrShortBuffer
	}
	buf := bufs[0][offset:]
	const wouldBlock = -11 // PartoutIOWouldBlock
	for {
		n := int(C.readPacket(&t.callbacks, (*C.uint8_t)(&buf[0]), C.size_t(len(buf))))
		if n != wouldBlock {
			if n <= 0 || n > len(buf) {
				return 0, io.ErrUnexpectedEOF
			}
			sizes[0] = n
			return 1, nil
		}
		handles := []windows.Handle{t.cancel, windows.Handle(t.callbacks.read_event)}
		event, err := windows.WaitForMultipleObjects(handles, false, windows.INFINITE)
		if err != nil {
			return 0, err
		}
		if event == windows.WAIT_OBJECT_0 {
			return 0, os.ErrClosed
		}
	}
}

func (t *activeTun) Write(bufs [][]byte, offset int) (int, error) {
	t.writer.Lock()
	defer t.writer.Unlock()
	if t.cancel == 0 {
		return 0, os.ErrClosed
	}
	for i, buf := range bufs {
		if offset < 0 || offset >= len(buf) {
			return i, io.ErrShortBuffer
		}
		packet := buf[offset:]
		if int(C.writePacket(&t.callbacks, (*C.uint8_t)(&packet[0]), C.size_t(len(packet)))) != len(packet) {
			return i, io.ErrShortWrite
		}
	}
	return len(bufs), nil
}
