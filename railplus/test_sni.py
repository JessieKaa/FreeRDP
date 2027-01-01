#!/usr/bin/python3
"""Run via dbus-run-session; emulate a watcher without touching the user's desktop."""
import os
import subprocess
import sys
import time
from gi.repository import Gio, GLib

if 'DBUS_SESSION_BUS_PID' not in os.environ and not os.environ.get('DBUS_SESSION_BUS_ADDRESS', '').startswith('unix:path=/tmp/dbus-'):
    sys.exit('Use dbus-run-session -- /usr/bin/python3 test_sni.py /path/to/railplus-test-tray')
WATCHER = 'org.kde.StatusNotifierWatcher'
ITEM = 'org.kde.StatusNotifierItem'
PROPS = 'org.freedesktop.DBus.Properties'
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
context = GLib.MainContext.default()
items = []


def call(name, path, interface, method, signature, *args):
    return bus.call_sync(name, path, interface, method, GLib.Variant(signature, args),
                         None, Gio.DBusCallFlags.NONE, 1500, None).unpack()


def register(connection, sender, path, interface, method, params, invocation):
    service, = params.unpack()
    items.append((sender, service) if service.startswith('/') else (service, '/StatusNotifierItem'))
    invocation.return_value(None)


def wait_for(condition):
    deadline = time.monotonic() + 4
    while not condition():
        if time.monotonic() > deadline or client.poll() is not None:
            raise RuntimeError(f'timed out waiting for {condition}; client={client.poll()}')
        context.iteration(False)
        time.sleep(.01)


xml = f'''<node><interface name="{WATCHER}"><method name="RegisterStatusNotifierItem">
<arg type="s" direction="in"/></method></interface></node>'''
node = Gio.DBusNodeInfo.new_for_xml(xml)
bus.register_object('/StatusNotifierWatcher', node.interfaces[0], register, None, None)
assert call('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus',
            'RequestName', '(su)', WATCHER, 4) == (1,)
client = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE,
                          env=dict(os.environ, RAILPLUS_TRAY='session', RAILPLUS_SHADOW='wecom', RAILPLUS_RESTORE='wecom', DISPLAY=''))
try:
    wait_for(lambda: items)
    item = items[0]
    props, = call(*item, PROPS, 'GetAll', '(s)', ITEM)
    assert props['Status'] == 'Active', props
    width, height, data = props['IconPixmap'][0]
    assert (width, height) == (2, 2) and bytes(data) == bytes.fromhex('ff112233') * 4, data
    for method in ('ReleaseName', 'RequestName'):
        args = ('(s)', WATCHER) if method == 'ReleaseName' else ('(su)', WATCHER, 4)
        assert call('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus',
                    method, *args) == (1,)
    wait_for(lambda: len(items) == 2)
    assert items[1] == item
    call(*item, ITEM, 'Activate', '(ii)', 0, 0)
    wait_for(lambda: call(*item, PROPS, 'Get', '(ss)', ITEM, 'Status') == ('Passive',))
    wait_for(lambda: len(items) == 3)
    second = items[2]
    assert second != item
    cached, = call(*second, PROPS, 'GetAll', '(s)', ITEM)
    assert cached['IconPixmap'] == props['IconPixmap'] and cached['Status'] == 'Active'
    client.stdin.write(b'd')
    client.stdin.flush()

    def removed():
        try:
            call(*item, PROPS, 'Get', '(ss)', ITEM, 'Status')
        except GLib.Error:
            return True
        return False

    wait_for(removed)
    assert call(*second, PROPS, 'Get', '(ss)', ITEM, 'Status') == ('Active',)
    wait_for(lambda: len(items) == 4)
    local = items[3]
    local_props, = call(*local, PROPS, 'GetAll', '(s)', ITEM)
    assert local_props['Id'] == 'railplus-wecom-restore'
    assert local_props['Title'] == '企业微信（本地恢复）'
    assert bytes(local_props['IconPixmap'][0][2]) == bytes.fromhex('ff445566') * 4
    call(*local, ITEM, 'Activate', '(ii)', 0, 0)
    item = second
    wait_for(removed)
    call(*local, ITEM, 'Activate', '(ii)', 0, 0)
    item = local
    wait_for(removed)
    wait_for(lambda: len(items) == 5)
    item = items[4]
    assert call(*item, PROPS, 'Get', '(ss)', ITEM, 'Status') == ('Active',)
    client.stdin.write(b'q')
    client.stdin.flush()
    assert client.wait(timeout=4) == 0
    assert removed()
    print('PASS: shadow, ARGB, watcher restart, click, cache, distinct owners, hide/delete, local restore, stale clicks and disconnect')
finally:
    if client.poll() is None:
        client.kill()
        client.wait()
