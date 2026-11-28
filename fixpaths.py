import io, re

for label, p in [('kotlin', 'mobile/android/app/src/main/cpp/CMakeLists.txt'),
                 ('flutter', 'mobile/flutter_app/android/app/src/main/cpp/CMakeLists.txt')]:
    t = io.open(p, encoding='utf-8').read()
    for m in re.finditer(r'CMAKE_CURRENT_SOURCE_DIR\}/([./]+)"', t):
        ups = m.group(1).count('../')
        print(label, 'ups:', ups, m.group(1))

# flutter needs: cpp up to TypeFast root.
# flutter cpp = TypeFast/mobile/flutter_app/android/app/src/main/cpp
#   1=main 2=src 3=app 4=android 5=flutter_app 6=mobile 7=TypeFast
p = 'mobile/flutter_app/android/app/src/main/cpp/CMakeLists.txt'
t = io.open(p, encoding='utf-8').read()
# rewrite REMOTEFLASH_ROOT deterministically: 7 ups
t = re.sub(r'(REMOTEFLASH_ROOT "\$\{CMAKE_CURRENT_SOURCE_DIR\}/)[./]+(" ABSOLUTE)',
           r'\g<1>../../../../../../..\g<2>', t)
# vcpkg: derive from root, not relative guessing
t = re.sub(r'get_filename_component\(VCPKG_ANDROID "\$\{CMAKE_CURRENT_SOURCE_DIR\}/[./]+/vcpkg_installed/arm64-android" ABSOLUTE\)',
           'set(VCPKG_ANDROID "${REMOTEFLASH_ROOT}/mobile/android/vcpkg_installed/arm64-android")', t)
io.open(p, 'w', encoding='utf-8', newline='').write(t)
print('rewritten')

t = io.open(p, encoding='utf-8').read()
for m in re.finditer(r'(REMOTEFLASH_ROOT|VCPKG_ANDROID)[^\n]*', t):
    print(m.group(0)[:110])
