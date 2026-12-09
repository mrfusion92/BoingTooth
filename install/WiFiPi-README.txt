wifipi.device with the Raspberry Pi 3A+ fix
===========================================

On the Raspberry Pi 3A+ one line (BT_WL_ON) powers both Wi-Fi and Bluetooth.
WiFiPi.device switches it off and on when it starts. That restarts the
Bluetooth chip under boingtooth.device, and Bluetooth stops working.

The wifipi.device in this package is WiFiPi.device by Michal Schulz, built
from the upstream source with one change: it does not switch the line off and
on when it is already on (the Raspberry Pi firmware switches it on at boot).
Nothing else is changed. On the other boards the change makes no difference.

Upstream source:  https://github.com/michalsc/WiFiPi.device
Upstream commit:  1752e4f
The change:       0001-keep-bt-wl-on.patch (in this drawer)
License:          Mozilla Public License 2.0, https://mozilla.org/MPL/2.0/
                  (the same license as WiFiPi.device and BoingTooth)

The installer keeps the replaced file as DEVS:Networks/wifipi.device.orig.
To go back, copy that file over DEVS:Networks/wifipi.device.
