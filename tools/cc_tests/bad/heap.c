int main(void){ for(;;){ char *p=malloc(100000); if(!p){ puts("full"); exit(7);} memset(p,1,100000);} } // want: exit 7
