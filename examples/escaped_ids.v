// Escaped identifiers (Verilog-2005 2.7.1): names with brackets, as produced by other synthesis tools
module escaped_ids (\a[0] , \a[1] , \sum[0] , \sum[1] );
    input \a[0] , \a[1] ;
    output \sum[0] , \sum[1] ;
    assign \sum[0] = \a[0] ^ \a[1] ;
    assign \sum[1] = \a[0] & \a[1] ;
endmodule
