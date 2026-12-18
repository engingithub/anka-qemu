int main(){
    char buffer[4096];
    int n=read_bytes(buffer,4096);
    while(n>0){
        if(write_bytes(buffer,n)!=n){return 2;}
        n=read_bytes(buffer,4096);
    }
    if(n!=0){return 1;}
    return 0;
}
