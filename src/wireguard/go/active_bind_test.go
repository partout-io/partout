// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

package main

import (
	"net"
	"testing"

	"golang.zx2c4.com/wireguard/conn"
)

type testInterfaceBind struct {
	conn.Bind
	indices   [2]uint32
	blackhole [2]bool
}

func (b *testInterfaceBind) BindSocketToInterface4(index uint32, drop bool) error {
	b.indices[0], b.blackhole[0] = index, drop
	return nil
}

func (b *testInterfaceBind) BindSocketToInterface6(index uint32, drop bool) error {
	b.indices[1], b.blackhole[1] = index, drop
	return nil
}

func TestActiveBindReopensOnCurrentInterfaces(t *testing.T) {
	udp := &testInterfaceBind{Bind: conn.NewStdNetBind()}
	b := &activeBind{Bind: udp}
	defer b.Close()
	var path [2]uint32
	b.interfaces = func() (uint32, uint32) {
		if err := b.Send(nil, nil); err != net.ErrClosed {
			t.Fatal("send allowed during routing setup", err)
		}
		return path[0], path[1]
	}
	if _, _, err := b.Open(0); err == nil {
		t.Fatal("accepted an offline path")
	}
	// A failed Open must release the sockets before the next attempt.
	for _, path = range [][2]uint32{{7, 0}, {0, 8}, {9, 10}} {
		if _, _, err := b.Open(0); err != nil {
			t.Fatal(err)
		}
		if udp.indices != path || udp.blackhole != [2]bool{path[0] == 0, path[1] == 0} {
			t.Fatal(path, udp.indices, udp.blackhole)
		}
		b.Close()
	}
}
