pkgname=libtmux
pkgver=0.1.0
pkgrel=1
pkgdesc='Direct Unix socket client library for tmux 3.8a'
arch=('x86_64')
# The source repository does not declare a distribution license.
depends=('glibc')
makedepends=('git')
checkdepends=('pkgconf' 'strace' 'tmux')
optdepends=('tmux: run a local tmux server')
# Keep native object code in libtmux.a for consumers using other toolchains.
options=('staticlibs' '!lto')

# Run makepkg from the root of the local libtmux Git checkout.
_commit=6cf3c063727287843f3104c71a0520271767222d
source=("libtmux-source::git+file://${startdir}#commit=${_commit}")
sha256sums=('SKIP')

build() {
    make -C "$srcdir/libtmux-source" PREFIX=/usr
}

check() {
    make -C "$srcdir/libtmux-source" PREFIX=/usr check
}

package() {
    make -C "$srcdir/libtmux-source" PREFIX=/usr DESTDIR="$pkgdir" install
}
