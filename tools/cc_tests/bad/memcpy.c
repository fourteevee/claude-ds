int main(void){ memcpy((char*)0xffff0, (char*)0x200, 0x7fffffff); return 0; } // want: memcpy: bad pointer or length
