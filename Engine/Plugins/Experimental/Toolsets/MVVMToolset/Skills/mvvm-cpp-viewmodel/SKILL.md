---
name: mvvm-cpp-viewmodel
description: "How to write a native C++ MVVM ViewModel (a UMVVMViewModelBase subclass with FieldNotify fields, commands and entry ViewModels for lists) that widget Blueprints bind to the same way as a Blueprint ViewModel. Apply whenever a ViewModel should be created or extended in C++ rather than as a Blueprint asset."
---

Write the ViewModel as a native C++ class that derives from UMVVMViewModelBase. A widget Blueprint then binds to it exactly as it would to
a Blueprint ViewModel, with no special-casing. The MVVM ViewModel tools that create and edit ViewModels make Blueprint assets only. Write
C++ ViewModels as source files.

Before writing anything:
1. Look for an existing ViewModel that already covers this concept. List the ViewModels under the project's content and source paths, and
   search the source for classes that derive from UMVVMViewModelBase. If one maps to the feature but lacks some fields, ask the user
   whether to extend it or make a new one. Don't silently duplicate it.
2. Pick the project's conventions from the nearest existing C++ ViewModels and follow them over the defaults below. Check:
   - the base class (many projects have their own UMVVMViewModelBase subclass, e.g. a per-player base)
   - the class name suffix (VM or ViewModel)
   - the folder (often a ViewModels/ folder in the module that owns the data)
   - the specifier order
   - whether fields are UPROPERTYs or FieldNotify getter functions
3. Put the class in the module that owns the data it presents, not in a widget module. Add "ModelViewViewModel" to that module's
   Build.cs dependencies, and add "FieldNotification" if the module doesn't already pick it up.

A ViewModel is a thin data provider:
- One ViewModel per conceptual use case. Several widgets may each use a subset of it.
- It never references, creates, finds or sets widgets, and includes no UMG widget headers. Data flows to widgets only through bindings.
- It reads from the systems that own the data (subsystems, components, services) and reshapes the data for display. Gameplay rules,
  analytics and structural changes belong in those systems, not in the ViewModel.
- Commands (button presses, selections) are UFUNCTIONs that forward intent to the owning system. The authoritative state comes back
  through the normal update path. Don't treat a value the ViewModel recorded itself as the truth.
- Hold external objects as TWeakObjectPtr (UPROPERTY(Transient) when it should be visible to GC tooling) and re-resolve them before use.
  Don't cache raw pointers to services.

Fields (one per thing a widget displays):
- Default form, private with an accessor:
      UPROPERTY(BlueprintReadOnly, FieldNotify, Getter, Category = "...", meta = (AllowPrivateAccess))
      FText DisplayName;
  plus "const FText& GetDisplayName() const { return DisplayName; }" in the public section.
- Use BlueprintReadOnly unless a widget must write the value. For a two-way field, add BlueprintReadWrite and Setter, and write the setter
  with UE_MVVM_SET_PROPERTY_VALUE.
- Add VisibleAnywhere if the project does, so the value shows in the ViewModel debugger.
- Set fields only through UE_MVVM_SET_PROPERTY_VALUE(Field, NewValue). It compares first and broadcasts only on a real change (FText
  compares with IdenticalTo). Use UE_MVVM_SET_PROPERTY_VALUE_INLINE for bitfields. Assigning a field directly skips the notification, and
  the widget goes stale.
- A derived value should be a FieldNotify getter function, not a stored copy:
      UFUNCTION(BlueprintPure, FieldNotify)
      bool IsEmpty() const;
  Broadcast it with UE_MVVM_BROADCAST_FIELD_VALUE_CHANGED(IsEmpty) whenever an input it depends on changes, usually right after setting
  that input.
- If you modify a container in place (Add, Remove, Sort), call UE_MVVM_BROADCAST_FIELD_VALUE_CHANGED(Field) yourself. Container compares
  are O(n), so don't push large arrays every frame.
- Give each field and accessor a short comment saying what the data represents.

Lists (ListView, TileView, TreeView or a panel driven by an array):
- Expose a FieldNotify TArray<TObjectPtr<UMyEntryVM>>, never an array of raw structs or data assets. The entry widget receives one entry
  ViewModel per item.
- Make the entry ViewModel a small UMVVMViewModelBase subclass with display fields plus a private reference to the item it stands for.
  The owning ViewModel creates it with NewObject<UMyEntryVM>(this), so mark it
  UCLASS(meta = (MVVMAllowedContextCreationType = "Manual")). Every entry must be a distinct object: the same object twice in a list
  view is a fatal error.
- Rebuild the array only when the set of items changes, and reuse entry objects where you can. Replacing the array rebuilds every bound
  list and loses scroll and focus. For selection or per-item state changes, update the field on the affected entries and leave the array
  alone.
- Wire the list on the widget side with a ViewModel extension and a binding. The MVVM widget-binding skill covers that.

Creation and lifetime:
- Set MVVMAllowedContextCreationType (or MVVMDisallowedContextCreationType) on the UCLASS so designers can only pick creation types that
  work: "Manual", "CreateInstance", "GlobalViewModelCollection", "PropertyPath", "Resolver" or "Context". A ViewModel that needs to be
  initialized by its owner is "Manual". A self-populating one can allow "CreateInstance".
- If the ViewModel subscribes to delegates, unbind in the same place it rebinds, so re-initialization doesn't stack handlers. Tear down
  the subscriptions when the source goes away.
- Data sources that initialize asynchronously: populate once they're ready, and show sensible defaults until then.
- Add a non-shipping way to fill the ViewModel with sample data (e.g. a function under #if !UE_BUILD_SHIPPING, or a console command or
  cvar), so the UI can be checked without a live data source.

Class skeleton (adjust it to the project's conventions):
      UCLASS(MinimalAPI, BlueprintType, meta = (MVVMAllowedContextCreationType = "Manual|CreateInstance"))
      class UMyFeatureVM : public UMVVMViewModelBase
      {
          GENERATED_BODY()
      public:
          /** Title shown at the top of the panel. */
          const FText& GetTitle() const { return Title; }
          /** Rows displayed in the list, one entry ViewModel per item. */
          const TArray<TObjectPtr<UMyFeatureEntryVM>>& GetEntries() const { return Entries; }

          /** True when there is nothing to show. */
          UFUNCTION(BlueprintPure, FieldNotify)
          bool IsEmpty() const { return Entries.IsEmpty(); }

          /** Asks the owning system to refresh its data. */
          UFUNCTION(BlueprintCallable, Category = "MyFeature")
          void RequestRefresh();
      private:
          UPROPERTY(BlueprintReadOnly, FieldNotify, Getter, Category = "MyFeature", meta = (AllowPrivateAccess))
          FText Title;
          UPROPERTY(BlueprintReadOnly, FieldNotify, Getter, Category = "MyFeature", meta = (AllowPrivateAccess))
          TArray<TObjectPtr<UMyFeatureEntryVM>> Entries;
      };
  Export the class with the module's API macro (or MinimalAPI) when other modules or Blueprints use it. Follow the project's C++ coding
  standard for naming, comments and includes.

After writing the code:
- A new UCLASS, UPROPERTY or UFUNCTION is a reflection change, which Live Coding can't apply reliably. Build the editor target and restart
  the editor before using the class. Confirm with the user that restarting the editor is ok, don't just do it yourself.
- Confirm it's visible to MVVM: list the bindable fields of the new class, and check that every field and FieldNotify getter you declared
  is there.
- Add it to the widget, create the bindings (following the MVVM widget-binding skill) and compile the widget Blueprint. Fix every MVVM
  binding warning or error.
- Push sample values through the ViewModel (the debug path above) and check that the widget updates, with no binding warnings in the log.
