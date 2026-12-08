"""Read-only device-global NVML counters, sampled only around fixture reads."""
import ctypes as c
import time


class Nvml:
    def __init__(self):
        self.lib = c.WinDLL('nvml.dll')
        self.check(self.lib.nvmlInit_v2())
        self.device = c.c_void_p()
        self.check(self.lib.nvmlDeviceGetHandleByIndex_v2(0, c.byref(self.device)))

    @staticmethod
    def check(code):
        if code:
            raise RuntimeError('NVML error '+str(code))

    def scalar(self, function, *args):
        result = c.c_uint()
        self.check(getattr(self.lib, function)(self.device, *args, c.byref(result)))
        return result.value

    def sample(self):
        class Util(c.Structure):
            _fields_ = [('gpu', c.c_uint), ('memory', c.c_uint)]
        utilization = Util()
        self.check(self.lib.nvmlDeviceGetUtilizationRates(self.device, c.byref(utilization)))
        return dict(wall_ns=time.time_ns(), pstate=self.scalar('nvmlDeviceGetPowerState'),
                    sm_mhz=self.scalar('nvmlDeviceGetClockInfo', 1),
                    power_mw=self.scalar('nvmlDeviceGetPowerUsage'), memory_mhz=self.scalar('nvmlDeviceGetClockInfo', 2), gpu_percent=utilization.gpu,
                    memory_percent=utilization.memory)
