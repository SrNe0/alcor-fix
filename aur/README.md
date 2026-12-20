# Package `alcor-au6625-dkms` (AUR: pending)

Until the AUR account is available the package is installed from this directory: `makepkg -si` (remove: `sudo pacman -R alcor-au6625-dkms`).

Files for the AUR repository (`PKGBUILD`, `alcor-au6625-dkms.install`, `.SRCINFO`). The AUR repo must contain only those three files.
The package downloads the GitHub tag `v<pkgver>` and installs `dkms/alcor-au6625-<pkgver>` in `/usr/src`.

Release of a new version (for example 0.8): make the tag, then in this directory
```
# edit pkgver (and reset pkgrel=1), and the DKMS tree name in the repository (dkms/alcor-au6625-0.8)
updpkgsums                           # recalculates sha256sums from the tag's tarball
makepkg --printsrcinfo > .SRCINFO
makepkg -f                           # builds without installing; namcap PKGBUILD *.pkg.tar.zst
```
Then copy the three files to the AUR clone, `git add PKGBUILD alcor-au6625-dkms.install .SRCINFO`, commit and push to `ssh://aur@aur.archlinux.org/alcor-au6625-dkms.git`.
