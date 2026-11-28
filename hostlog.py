t = open('host/host_network.cpp', encoding='utf-8').read()
old = '''                std::string utf8(reinterpret_cast<const char*>(complete->data() + 1), complete->size() - 1);
                const std::wstring wide = utf8ToWide(utf8);'''
assert old in t, 'anchor'
t = t.replace(old, '''                std::string utf8(reinterpret_cast<const char*>(complete->data() + 1), complete->size() - 1);
                std::fprintf(stderr, "textinput: received %zu bytes\\n", utf8.size());
                const std::wstring wide = utf8ToWide(utf8);''')
open('host/host_network.cpp', 'w', encoding='utf-8').write(t)
print('host logged')
