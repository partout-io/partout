// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

package main

import (
	"errors"
	"net"
	"sync"

	"golang.zx2c4.com/wireguard/conn"
)

// Windows recreates both sockets on every BindUpdate. Keep cookie replies
// and peer traffic off the new sockets until their routes are configured.
type activeBind struct {
	conn.Bind
	interfaces func() (uint32, uint32)
	gate       sync.RWMutex
}

func (b *activeBind) Open(port uint16) ([]conn.ReceiveFunc, uint16, error) {
	b.gate.Lock()
	defer b.gate.Unlock()
	receivers, port, err := b.Bind.Open(port)
	if err != nil {
		return nil, 0, err
	}
	if err := b.configure(len(receivers)); err != nil {
		b.Bind.Close()
		return nil, 0, err
	}
	return receivers, port, nil
}

func (b *activeBind) configure(families int) error {
	// On Windows, wireguard-go's BindSocketToInterface4/6 methods assume
	// their respective UDP sockets exist. StdNetBind has no reliable way
	// to identify the family when only one socket opens.
	//
	// Require both sockets even on single-stack networks. If a family has
	// no physical interface, we blackhole its traffic below.
	if families != 2 {
		return errors.New("missing UDP socket family")
	}
	v4, v6 := b.interfaces()
	if v4 == 0 && v6 == 0 {
		return errors.New("no physical interface")
	}
	policy, ok := b.Bind.(conn.BindSocketToInterface)
	if !ok {
		return errors.New("bind does not support interface selection")
	}
	if err := policy.BindSocketToInterface4(v4, v4 == 0); err != nil {
		return err
	}
	return policy.BindSocketToInterface6(v6, v6 == 0)
}

func (b *activeBind) Send(bufs [][]byte, ep conn.Endpoint) error {
	if !b.gate.TryRLock() {
		return net.ErrClosed
	}
	defer b.gate.RUnlock()
	return b.Bind.Send(bufs, ep)
}
