use proc_macro::TokenStream;
#[proc_macro]
pub fn echo(input: TokenStream) -> TokenStream {
    assert_eq!(input.clone().into_iter().count(), 3);
    let from_string: TokenStream = input.to_string().parse().unwrap();
    from_string.into_iter().collect()
}

#[proc_macro_derive(Answer)]
pub fn answer(input: TokenStream) -> TokenStream {
    assert_eq!(input.to_string(), "struct Question;");
    "impl Question { fn answer() -> i32 { 42 } }".parse().unwrap()
}

#[proc_macro_attribute]
pub fn twice(args: TokenStream, item: TokenStream) -> TokenStream {
    assert_eq!(args.to_string(), "two");
    let mut tokens = item;
    tokens.extend("fn second() -> i32 { first() * 2 }".parse::<TokenStream>().unwrap());
    tokens
}
