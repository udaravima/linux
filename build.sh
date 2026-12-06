export CROSS_COMPILE=aarch64-linux-gnu-
export ARCH=arm64

make msm8917_defconfig
make -j12 Image modules
make ARCH=arm64 dtbs

rm -rf out-modules
make INSTALL_MOD_PATH="$PWD/out-modules" modules_install
rm -f out-modules/lib/modules/*/build out-modules/lib/modules/*/source
mkdir -p out-modules/etc/modprobe.d
printf '%s\n' \
	'blacklist qcom-camss' \
	'blacklist i2c-qcom-cci' \
	'blacklist hi846' \
	'blacklist s5k5e3yx' \
	> out-modules/etc/modprobe.d/camera-blacklist.conf
ver=$(make -s kernelrelease)
tar -C out-modules -czf "camera-modules-$ver.tar.gz" "lib/modules/$ver" etc/modprobe.d/camera-blacklist.conf
echo "camera modules: camera-modules-$ver.tar.gz"