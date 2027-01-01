// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

package main

import (
	"testing"
	"time"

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

func (b *testInterfaceBind) Send([][]byte, conn.Endpoint) error { return nil }

func TestActiveBindReopensOnCurrentInterfaces(t *testing.T) {
	udp := &testInterfaceBind{Bind: conn.NewStdNetBind()}
	b := &activeBind{Bind: udp}
	defer b.Close()
	b.interfaces = func() (uint32, uint32) { return 0, 0 }
	if _, _, err := b.Open(0); err == nil {
		t.Fatal("accepted an offline path")
	}
	// A failed Open must release the sockets before the next attempt.
	for _, path := range [][2]uint32{{7, 0}, {0, 8}, {9, 10}} {
		sent := make(chan error, 1)
		b.interfaces = func() (uint32, uint32) {
			go func() { sent <- b.Send(nil, nil) }()
			select {
			case err := <-sent:
				t.Fatal("send completed during routing setup", err)
			case <-time.After(10 * time.Millisecond):
			}
			return path[0], path[1]
		}
		if _, _, err := b.Open(0); err != nil {
			t.Fatal(err)
		}
		select {
		case err := <-sent:
			if err != nil {
				t.Fatal(err)
			}
		case <-time.After(time.Second):
			t.Fatal("send blocked after routing setup")
		}
		if udp.indices != path || udp.blackhole != [2]bool{path[0] == 0, path[1] == 0} {
			t.Fatal(path, udp.indices, udp.blackhole)
		}
		b.Close()
	}
}
