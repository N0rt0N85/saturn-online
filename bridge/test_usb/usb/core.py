"""The FT245R as test_bridge.py needs it: IN packets start with 2 status bytes, every third OUT is refused (a timeout:
the chip's buffer full), and the device is gone once the "Saturn" (a TCP server) closes. Control transfers are printed."""
import os
import socket
import time


class USBError(IOError):
    def __init__(self, strerror, error_code=None, errno=None):
        IOError.__init__(self, errno, strerror)
        self.backend_error_code = error_code


class USBTimeoutError(USBError):
    pass


class Device:
    def __init__(self, s):
        self.s, self.buf, self.writes, self.gone = s, b"", 0, False

    def is_kernel_driver_active(self, i):
        raise NotImplementedError("Windows")

    def set_configuration(self):
        pass

    def ctrl_transfer(self, rt, req, val=0, idx=0, data=None, timeout=None):
        print("SHIM ctrl %02x %02x %d %d" % (rt, req, val, idx), flush=True)
        return 0

    def read(self, ep, n, timeout=None):
        assert ep == 0x81 and n == 64, (ep, n)
        if not self.buf and not self.gone:
            self.s.settimeout(0.002)    # the latency timer: a status packet even with nothing
            try:
                d = self.s.recv(4096)
                self.gone = not d
                self.buf += d
            except socket.timeout:
                pass
            except OSError:
                self.gone = True
        if self.gone and not self.buf:
            raise USBError("No such device (it may have been disconnected)", -4, 19)
        d, self.buf = self.buf[:62], self.buf[62:]
        return bytearray(b"\x01\x60" + d)

    def write(self, ep, d, timeout=None):
        assert ep == 0x02 and len(d) <= 64, (ep, len(d))
        if self.gone:
            raise USBError("No such device (it may have been disconnected)", -4, 19)
        self.writes += 1
        if self.writes % 3 == 0:
            time.sleep((timeout or 20) / 1000.0)
            raise USBTimeoutError("Operation timed out", -7, 116)
        try:
            self.s.sendall(bytes(d))
        except OSError:
            self.gone = True
            raise USBError("No such device (it may have been disconnected)", -4, 19)
        return len(d)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def find(idVendor=None, idProduct=None, backend=None):
    if (idVendor, idProduct) != (0x0403, 0x6001) or not os.environ.get("SHIM_SATURN_PORT"):
        return None
    try:
        return Device(socket.create_connection(("127.0.0.1", int(os.environ["SHIM_SATURN_PORT"])), timeout=2))
    except OSError:
        return None
