int main(){
    char buffer[4097];
    if(read_bytes(buffer,4097)!=(0-1)){return 1;}
    if(read_bytes(buffer,4096)!=4096){return 2;}
    if(write_bytes(buffer,4097)!=(0-1)){return 3;}
    int i=0;
    while(i<16){
        if(write_bytes(buffer,4096)!=4096){return 4;}
        i=i+1;
    }
    if(write_bytes(buffer,1)!=(0-1)){return 5;}
    return 42;
}
